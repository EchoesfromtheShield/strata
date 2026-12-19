// STRATA v0.5.2 — Protected Death Tails
// Genesis Mini hardware:
// Port 1: TLV320DAC3100
// Port 2: NeoPixel Matrix 5x5
// Port 3: Light Sensor
// Port 4: Photonic Organ LED on pad A / GPIO1

#include <Wire.h>
#include <Adafruit_TLV320DAC3100.h>
#include <Adafruit_NeoPixel.h>
#include <ESP_I2S.h>
#include <esp_system.h>
#include <math.h>

// =============================================================================
// HARDWARE CONFIGURATION
// =============================================================================

// Shared I2C bus
constexpr int PIN_I2C_SDA = 10;
constexpr int PIN_I2C_SCL = 11;

// Port 1: custom TLV320DAC3100
constexpr int PIN_DAC_RESET = 2;
constexpr int PIN_I2S_WS = 3;
constexpr int PIN_I2S_BCLK = 14;
constexpr int PIN_I2S_DOUT = 12;

// Port 2: NeoPixel Matrix 5x5
constexpr int PIN_MATRIX = 6;
constexpr int MATRIX_WIDTH = 5;
constexpr int MATRIX_HEIGHT = 5;
constexpr int MATRIX_PIXELS = 25;
constexpr uint8_t MATRIX_BRIGHTNESS = 22;

// Port 3: light sensor
constexpr int PIN_LIGHT_SENSOR = 9;

// The sensor is calibrated at startup with the Photonic Organ switched off.
// Normal room light becomes the zero point, so dim LED phases behave like
// the previously hand-covered sensor without requiring physical covering.
constexpr int LIGHT_BASELINE_SAMPLES = 96;
constexpr uint32_t LIGHT_BASELINE_SETTLE_MS = 180;
constexpr int LIGHT_DEADBAND = 45;
constexpr float LIGHT_ACTIVE_SPAN = 1400.0f;
constexpr float LIGHT_CURVE_EXPONENT = 1.45f;
constexpr float LIGHT_SMOOTHING = 0.035f;

// Port 4: Photonic Organ on custom perfboard
// Slot 4 pad A / P4_IO0 is GPIO1.
// GPIO1 -> resistor -> LED anode.
// LED cathode -> GND.
constexpr int PIN_PHOTONIC_LED = 1;
constexpr uint32_t PHOTONIC_PWM_FREQUENCY = 5000;
constexpr uint8_t PHOTONIC_PWM_RESOLUTION_BITS = 8;
constexpr uint16_t PHOTONIC_PWM_MAX = 255;

constexpr uint8_t DAC_ADDRESS = 0x18;

// =============================================================================
// AUDIO CONFIGURATION
// =============================================================================

constexpr uint32_t SAMPLE_RATE = 16000;
constexpr size_t FRAMES_PER_BUFFER = 128;

// Tonal voices may steal the quietest tonal voice when saturated.
// Death-noise voices use a protected pool and are never stolen.
constexpr int TONAL_VOICES = 5;
constexpr int DEATH_VOICES = 3;
constexpr int MAX_VOICES = TONAL_VOICES + DEATH_VOICES;

constexpr float TWO_PI_F = 6.28318530718f;
constexpr float MASTER_AMPLITUDE = 18000.0f;

// Birth notes alternate between two related harmonic worlds.
// E minor pentatonic: E G A B D
// A minor pentatonic: A C D E G
// The i -> iv movement is clearly audible while remaining compatible.
constexpr int HARMONY_COUNT = 2;
constexpr int HARMONY_ROOT_MIDI[HARMONY_COUNT] = {
  40,  // E2
  45   // A2
};

constexpr int HARMONY_SCALE_DEGREES[HARMONY_COUNT][5] = {
  { 0, 3, 5, 7, 10 },
  { 0, 3, 5, 7, 10 }
};

constexpr float HARMONY_DRONE_ROOT_HZ[HARMONY_COUNT] = {
  82.41f,   // E2
  110.00f   // A2
};

constexpr float HARMONY_DRONE_FIFTH_HZ[HARMONY_COUNT] = {
  123.47f,  // B2
  164.81f   // E3
};

const char* const HARMONY_NAMES[HARMONY_COUNT] = {
  "E MIN PENTA",
  "A MIN PENTA"
};

constexpr float DEATH_NOISE_GAIN = 0.12f;
constexpr float DEATH_NOISE_PROBABILITY = 0.35f;

// Births remain additional events, but their limiter is now permissive.
constexpr uint32_t MIN_BIRTH_NOTE_INTERVAL_MS = 320;

// Metabolic notes are no longer an emergency fallback.
// They form a continuous musical metabolism whose density follows the phase.
constexpr uint32_t METABOLIC_DORMANT_MIN_MS = 1800;
constexpr uint32_t METABOLIC_DORMANT_MAX_MS = 3000;
constexpr uint32_t METABOLIC_GERMINATING_MIN_MS = 850;
constexpr uint32_t METABOLIC_GERMINATING_MAX_MS = 1550;
constexpr uint32_t METABOLIC_EXPANDING_MIN_MS = 320;
constexpr uint32_t METABOLIC_EXPANDING_MAX_MS = 760;
constexpr uint32_t METABOLIC_COLLAPSING_MIN_MS = 430;
constexpr uint32_t METABOLIC_COLLAPSING_MAX_MS = 980;

constexpr float DRONE_GLIDE_COEFFICIENT = 0.00005f;

// =============================================================================
// TIMING
// =============================================================================

constexpr uint32_t LIGHT_READ_INTERVAL_MS = 20;
constexpr uint32_t PHOTONIC_UPDATE_INTERVAL_MS = 10;
constexpr uint32_t MATRIX_UPDATE_INTERVAL_MS = 50;
constexpr uint32_t DIAGNOSTIC_INTERVAL_MS = 1000;

// =============================================================================
// OBJECTS
// =============================================================================

Adafruit_TLV320DAC3100 codec;
I2SClass audioI2S;

Adafruit_NeoPixel matrix(
  MATRIX_PIXELS,
  PIN_MATRIX,
  NEO_GRB + NEO_KHZ800
);

int16_t audioBuffer[FRAMES_PER_BUFFER * 2];

// =============================================================================
// RANDOM GENERATOR
// =============================================================================

uint32_t randomState = 0xA341316Cu;

uint32_t fastRandom() {
  randomState ^= randomState << 13;
  randomState ^= randomState >> 17;
  randomState ^= randomState << 5;
  return randomState;
}

float random01() {
  return static_cast<float>(fastRandom() & 0x00FFFFFF) /
         static_cast<float>(0x01000000);
}

int randomInt(int minimum, int maximumExclusive) {
  if (maximumExclusive <= minimum) {
    return minimum;
  }

  return minimum +
         static_cast<int>(
           fastRandom() %
           static_cast<uint32_t>(maximumExclusive - minimum)
         );
}

// =============================================================================
// GENERAL UTILITIES
// =============================================================================

float clamp01(float value) {
  if (value < 0.0f) {
    return 0.0f;
  }

  if (value > 1.0f) {
    return 1.0f;
  }

  return value;
}

int clampInt(int value, int minimum, int maximum) {
  if (value < minimum) {
    return minimum;
  }

  if (value > maximum) {
    return maximum;
  }

  return value;
}

float midiToFrequency(int midiNote) {
  return 440.0f * powf(
    2.0f,
    static_cast<float>(midiNote - 69) / 12.0f
  );
}

float triangleWave(float phase) {
  const float normalized = phase / TWO_PI_F;

  return 4.0f *
           fabsf(normalized - floorf(normalized + 0.5f)) -
         1.0f;
}

void wrapPhase(float& phase) {
  while (phase >= TWO_PI_F) {
    phase -= TWO_PI_F;
  }
}

void haltWithError(const char* message) {
  Serial.print("FATAL ERROR: ");
  Serial.println(message);

  matrix.clear();

  for (int i = 0; i < MATRIX_PIXELS; ++i) {
    matrix.setPixelColor(i, matrix.Color(40, 0, 0));
  }

  matrix.show();

  while (true) {
    delay(1000);
  }
}

// =============================================================================
// CELLULAR WORLD
// =============================================================================

enum WorldPhase : uint8_t {
  PHASE_DORMANT,
  PHASE_GERMINATING,
  PHASE_EXPANDING,
  PHASE_COLLAPSING
};

// Explicit declarations are required because Arduino's automatic prototype
// generator can otherwise place declarations before WorldPhase is defined.
WorldPhase determineNaturalPhase();
uint16_t requiredStepsForPhase(WorldPhase targetPhase);
const char* phaseName(WorldPhase phase);

struct Cell {
  float energy;
  float flash;
  uint16_t age;
  uint16_t lifespan;
};

Cell cells[MATRIX_PIXELS];
Cell nextCells[MATRIX_PIXELS];

WorldPhase worldPhase = PHASE_DORMANT;
WorldPhase phaseCandidate = PHASE_DORMANT;

uint16_t phaseCandidateSteps = 0;
uint16_t overcrowdedSteps = 0;

int activeCellCount = 0;
float averageWorldEnergy = 0.0f;

int collapseStepsRemaining = 0;

uint32_t worldStepCounter = 0;
uint32_t forcedCollapseStep = 200;

// Slot 4 is occupied by the Photonic Organ.
// Entropy remains an autonomous fixed parameter in this version.
int entropy = 42;

// Harmonic state. Every detected cell death toggles the target harmony.
int currentHarmonyIndex = 0;
uint32_t lastBirthNoteAt = 0;
uint32_t lastNoteEventAt = 0;
uint32_t nextMetabolicNoteAt = 0;

uint32_t totalBirthCount = 0;
uint32_t totalDeathCount = 0;

// The light reading contains ambient light and the Photonic Organ.
// Ambient light is measured once at startup and subtracted.
float ambientLightBaseline = 0.0f;
float effectiveLightValue = 0.0f;
float climateLight = 0.0f;
float smoothedLight = 0.0f;
int rawLightValue = 0;

// Photonic Organ state.
float photonicPhase = 0.0f;
float photonicBrightness = 0.0f;
float photonicTargetBrightness = 0.0f;
float photonicPulse = 0.0f;
uint8_t photonicDuty = 0;

int cellIndex(int x, int y) {
  return y * MATRIX_WIDTH + x;
}

float calculateNeighbourAverage(int x, int y) {
  float sum = 0.0f;
  int count = 0;

  for (int offsetY = -1; offsetY <= 1; ++offsetY) {
    for (int offsetX = -1; offsetX <= 1; ++offsetX) {
      if (offsetX == 0 && offsetY == 0) {
        continue;
      }

      const int neighbourX = x + offsetX;
      const int neighbourY = y + offsetY;

      if (
        neighbourX < 0 ||
        neighbourX >= MATRIX_WIDTH ||
        neighbourY < 0 ||
        neighbourY >= MATRIX_HEIGHT
      ) {
        continue;
      }

      sum += cells[cellIndex(neighbourX, neighbourY)].energy;
      count++;
    }
  }

  if (count == 0) {
    return 0.0f;
  }

  return sum / static_cast<float>(count);
}

// =============================================================================
// SYNTH VOICES
// =============================================================================

struct Voice {
  bool active;
  bool attacking;

  float frequency;
  float phaseA;
  float phaseB;

  float envelope;
  float attackStep;
  float decayMultiplier;

  float pan;
  float brightness;
  float noiseAmount;
  float gain;
};

Voice voices[MAX_VOICES];

// Explicit prototypes prevent Arduino's automatic prototype generator
// from declaring these functions before the Voice type is known.
void updateVoiceEnvelope(Voice& voice);
float generateVoiceSample(Voice& voice);
bool triggerBirthSound(int x, int y, float energy);
uint32_t calculateMetabolicInterval();
void scheduleNextMetabolicNote(uint32_t now);
void triggerMetabolicNote();

float filteredLeft = 0.0f;
float filteredRight = 0.0f;

float dronePhaseA = 0.0f;
float dronePhaseB = 0.0f;

float droneFrequencyA = HARMONY_DRONE_ROOT_HZ[0];
float droneFrequencyB = HARMONY_DRONE_FIFTH_HZ[0];
float targetDroneFrequencyA = HARMONY_DRONE_ROOT_HZ[0];
float targetDroneFrequencyB = HARMONY_DRONE_FIFTH_HZ[0];

int findTonalVoiceToUse() {
  for (int i = 0; i < TONAL_VOICES; ++i) {
    if (!voices[i].active) {
      return i;
    }
  }

  int quietestVoice = 0;
  float quietestEnvelope =
    voices[0].envelope * voices[0].gain;

  for (int i = 1; i < TONAL_VOICES; ++i) {
    const float effectiveEnvelope =
      voices[i].envelope * voices[i].gain;

    if (effectiveEnvelope < quietestEnvelope) {
      quietestEnvelope = effectiveEnvelope;
      quietestVoice = i;
    }
  }

  return quietestVoice;
}

int findFreeDeathVoice() {
  for (
    int i = TONAL_VOICES;
    i < MAX_VOICES;
    ++i
  ) {
    if (!voices[i].active) {
      return i;
    }
  }

  // Never steal an active death tail.
  return -1;
}

void startVoiceAtIndex(
  int voiceIndex,
  float frequency,
  float pan,
  float attackSeconds,
  float decaySeconds,
  float brightness,
  float noiseAmount,
  float gain
) {
  Voice& voice = voices[voiceIndex];

  voice.active = true;
  voice.attacking = true;

  voice.frequency = frequency;
  voice.phaseA = 0.0f;
  voice.phaseB = random01() * TWO_PI_F;

  voice.envelope = 0.0f;

  voice.attackStep =
    1.0f /
    fmaxf(
      1.0f,
      attackSeconds * static_cast<float>(SAMPLE_RATE)
    );

  voice.decayMultiplier = expf(
    -1.0f /
    fmaxf(
      1.0f,
      decaySeconds * static_cast<float>(SAMPLE_RATE)
    )
  );

  voice.pan = clamp01(pan);
  voice.brightness = clamp01(brightness);
  voice.noiseAmount = clamp01(noiseAmount);
  voice.gain = clamp01(gain);
}

void triggerVoice(
  float frequency,
  float pan,
  float attackSeconds,
  float decaySeconds,
  float brightness,
  float noiseAmount,
  float gain
) {
  startVoiceAtIndex(
    findTonalVoiceToUse(),
    frequency,
    pan,
    attackSeconds,
    decaySeconds,
    brightness,
    noiseAmount,
    gain
  );
}

bool triggerProtectedDeathVoice(
  float pan,
  float attackSeconds,
  float decaySeconds,
  float gain
) {
  const int voiceIndex =
    findFreeDeathVoice();

  if (voiceIndex < 0) {
    // All protected death voices are still decaying.
    // Skip the new audible noise rather than truncating an old tail.
    return false;
  }

  startVoiceAtIndex(
    voiceIndex,
    55.0f,
    pan,
    attackSeconds,
    decaySeconds,
    0.24f,
    1.0f,
    gain
  );

  return true;
}

void toggleHarmonyOnDeath() {
  currentHarmonyIndex =
    (currentHarmonyIndex + 1) % HARMONY_COUNT;

  targetDroneFrequencyA =
    HARMONY_DRONE_ROOT_HZ[currentHarmonyIndex];

  targetDroneFrequencyB =
    HARMONY_DRONE_FIFTH_HZ[currentHarmonyIndex];

  Serial.print("HARMONY -> ");
  Serial.println(HARMONY_NAMES[currentHarmonyIndex]);
}

bool triggerBirthSound(int x, int y, float energy) {
  // Every birth excites the Photonic Organ, even when the note itself
  // is suppressed by the global note-rate limiter.
  photonicPulse += 0.16f + energy * 0.18f;

  const uint32_t now = millis();

  if (
    lastBirthNoteAt != 0 &&
    now - lastBirthNoteAt <
      MIN_BIRTH_NOTE_INTERVAL_MS
  ) {
    return false;
  }

  lastBirthNoteAt = now;

  const int degree =
    HARMONY_SCALE_DEGREES[currentHarmonyIndex][y];

  int octaveOffset = 0;

  if (x >= 2) {
    octaveOffset += 12;
  }

  if (x >= 4) {
    octaveOffset += 12;
  }

  if (climateLight > 0.86f) {
    octaveOffset += 12;
  }

  const int midiNote =
    HARMONY_ROOT_MIDI[currentHarmonyIndex] +
    degree +
    octaveOffset;

  const float frequency =
    midiToFrequency(midiNote);

  const float entropyNormalized =
    static_cast<float>(entropy) / 100.0f;

  const float attack =
    0.018f +
    (1.0f - climateLight) * 0.12f;

  const float decay =
    0.70f +
    (1.0f - climateLight) * 2.20f +
    energy * 0.95f;

  const float brightness =
    0.20f +
    climateLight * 0.52f +
    entropyNormalized * 0.12f;

  triggerVoice(
    frequency,
    static_cast<float>(x) / 4.0f,
    attack,
    decay,
    brightness,
    0.0f,
    1.0f
  );

  lastNoteEventAt = now;

  return true;
}


uint32_t calculateMetabolicInterval() {
  uint32_t minimum = METABOLIC_DORMANT_MIN_MS;
  uint32_t maximum = METABOLIC_DORMANT_MAX_MS;

  switch (worldPhase) {
    case PHASE_DORMANT:
      minimum = METABOLIC_DORMANT_MIN_MS;
      maximum = METABOLIC_DORMANT_MAX_MS;
      break;

    case PHASE_GERMINATING:
      minimum = METABOLIC_GERMINATING_MIN_MS;
      maximum = METABOLIC_GERMINATING_MAX_MS;
      break;

    case PHASE_EXPANDING:
      minimum = METABOLIC_EXPANDING_MIN_MS;
      maximum = METABOLIC_EXPANDING_MAX_MS;
      break;

    case PHASE_COLLAPSING:
      minimum = METABOLIC_COLLAPSING_MIN_MS;
      maximum = METABOLIC_COLLAPSING_MAX_MS;
      break;
  }

  const float populationActivity =
    clamp01(
      static_cast<float>(activeCellCount) / 18.0f
    );

  const float combinedActivity =
    clamp01(
      populationActivity * 0.62f +
      averageWorldEnergy * 0.78f +
      climateLight * 0.18f
    );

  const float interpolated =
    static_cast<float>(maximum) -
    combinedActivity *
      static_cast<float>(maximum - minimum);

  const float jitter =
    0.82f +
    random01() * 0.36f;

  return static_cast<uint32_t>(
    interpolated * jitter
  );
}

void scheduleNextMetabolicNote(uint32_t now) {
  nextMetabolicNoteAt =
    now + calculateMetabolicInterval();
}

void triggerMetabolicNote() {
  const uint32_t now = millis();

  if (nextMetabolicNoteAt == 0) {
    scheduleNextMetabolicNote(now);
    return;
  }

  if (now < nextMetabolicNoteAt) {
    return;
  }

  if (activeCellCount <= 0) {
    nextMetabolicNoteAt = now + 700;
    return;
  }

  // Energy-weighted selection: brighter cells sing more often,
  // but every active cell remains eligible.
  float totalWeight = 0.0f;

  for (int i = 0; i < MATRIX_PIXELS; ++i) {
    if (cells[i].energy > 0.20f) {
      totalWeight +=
        0.15f + cells[i].energy;
    }
  }

  if (totalWeight <= 0.0f) {
    nextMetabolicNoteAt = now + 700;
    return;
  }

  float targetWeight =
    random01() * totalWeight;

  int selectedIndex = 0;

  for (int i = 0; i < MATRIX_PIXELS; ++i) {
    if (cells[i].energy <= 0.20f) {
      continue;
    }

    targetWeight -=
      0.15f + cells[i].energy;

    if (targetWeight <= 0.0f) {
      selectedIndex = i;
      break;
    }
  }

  const int x =
    selectedIndex % MATRIX_WIDTH;

  const int y =
    selectedIndex / MATRIX_WIDTH;

  const float energy =
    cells[selectedIndex].energy;

  const int degree =
    HARMONY_SCALE_DEGREES[currentHarmonyIndex][y];

  int octaveOffset = 0;

  if (x >= 2) {
    octaveOffset += 12;
  }

  if (
    x >= 4 &&
    (
      worldPhase == PHASE_EXPANDING ||
      climateLight > 0.62f
    )
  ) {
    octaveOffset += 12;
  }

  const int midiNote =
    HARMONY_ROOT_MIDI[currentHarmonyIndex] +
    degree +
    octaveOffset;

  float phaseGain = 0.64f;
  float attack = 0.045f;
  float decay = 1.30f;

  switch (worldPhase) {
    case PHASE_DORMANT:
      phaseGain = 0.58f;
      attack = 0.075f;
      decay = 1.80f;
      break;

    case PHASE_GERMINATING:
      phaseGain = 0.68f;
      attack = 0.045f;
      decay = 1.45f;
      break;

    case PHASE_EXPANDING:
      phaseGain = 0.82f;
      attack = 0.018f;
      decay = 0.95f;
      break;

    case PHASE_COLLAPSING:
      phaseGain = 0.70f;
      attack = 0.025f;
      decay = 1.15f;
      break;
  }

  decay +=
    (1.0f - climateLight) * 0.75f +
    energy * 0.45f;

  const float brightness =
    0.20f +
    climateLight * 0.45f +
    energy * 0.18f;

  triggerVoice(
    midiToFrequency(midiNote),
    static_cast<float>(x) / 4.0f,
    attack,
    decay,
    brightness,
    0.0f,
    phaseGain
  );

  photonicPulse += 0.07f;
  lastNoteEventAt = now;

  scheduleNextMetabolicNote(now);
}

void triggerDeathSound(int x, int y) {
  // Every biological death still toggles the harmonic state.
  // Only 35% of deaths produce the audible white-noise breath.
  toggleHarmonyOnDeath();

  photonicPulse += 0.10f;

  if (random01() > DEATH_NOISE_PROBABILITY) {
    return;
  }

  const float decaySeconds =
    1.15f +
    random01() * 1.15f;

  const bool deathVoiceStarted =
    triggerProtectedDeathVoice(
      static_cast<float>(x) / 4.0f,
      0.030f,
      decaySeconds,
      DEATH_NOISE_GAIN
    );

  if (deathVoiceStarted) {
    lastNoteEventAt = millis();
  } else {
    Serial.println(
      "DEATH NOISE SKIPPED: protected tails busy"
    );
  }
}

// =============================================================================
// WORLD GENERATION
// =============================================================================

void clearWorld() {
  for (int i = 0; i < MATRIX_PIXELS; ++i) {
    cells[i].energy = 0.0f;
    cells[i].flash = 0.0f;
    cells[i].age = 0;
    cells[i].lifespan = 0;
  }
}

void seedWorld() {
  clearWorld();

  const int seedCount = randomInt(4, 8);

  for (int i = 0; i < seedCount; ++i) {
    const int index = randomInt(0, MATRIX_PIXELS);

    cells[index].energy =
      0.65f +
      random01() * 0.35f;

    cells[index].flash = 1.0f;
    cells[index].age = 1;
    cells[index].lifespan =
      static_cast<uint16_t>(
        randomInt(14, 38)
      );

    totalBirthCount++;

    triggerBirthSound(
      index % MATRIX_WIDTH,
      index / MATRIX_WIDTH,
      cells[index].energy
    );
  }

  collapseStepsRemaining = 0;
  overcrowdedSteps = 0;

  worldStepCounter = 0;
  forcedCollapseStep = randomInt(150, 260);

  worldPhase = PHASE_GERMINATING;
  phaseCandidate = PHASE_GERMINATING;
  phaseCandidateSteps = 0;

  if (lastNoteEventAt == 0) {
    lastNoteEventAt = millis();
  }

  scheduleNextMetabolicNote(millis());

  Serial.print("WORLD RESEEDED | COLLAPSE TARGET STEP: ");
  Serial.println(forcedCollapseStep);
}

void updateWorldStatistics() {
  activeCellCount = 0;

  float totalEnergy = 0.0f;

  for (int i = 0; i < MATRIX_PIXELS; ++i) {
    totalEnergy += cells[i].energy;

    if (cells[i].energy > 0.25f) {
      activeCellCount++;
    }
  }

  averageWorldEnergy =
    totalEnergy /
    static_cast<float>(MATRIX_PIXELS);
}

WorldPhase determineNaturalPhase() {
  // Hysteresis prevents rapid oscillation around one threshold.
  switch (worldPhase) {
    case PHASE_DORMANT:
      if (
        activeCellCount >= 4 ||
        averageWorldEnergy >= 0.14f
      ) {
        return PHASE_GERMINATING;
      }

      return PHASE_DORMANT;

    case PHASE_GERMINATING:
      if (
        activeCellCount <= 1 &&
        averageWorldEnergy < 0.07f
      ) {
        return PHASE_DORMANT;
      }

      if (
        activeCellCount >= 13 &&
        averageWorldEnergy >= 0.30f
      ) {
        return PHASE_EXPANDING;
      }

      return PHASE_GERMINATING;

    case PHASE_EXPANDING:
      if (
        activeCellCount <= 8 ||
        averageWorldEnergy < 0.20f
      ) {
        return PHASE_GERMINATING;
      }

      return PHASE_EXPANDING;

    case PHASE_COLLAPSING:
      if (activeCellCount <= 2) {
        return PHASE_DORMANT;
      }

      return PHASE_GERMINATING;
  }

  return PHASE_DORMANT;
}

uint16_t requiredStepsForPhase(WorldPhase targetPhase) {
  switch (targetPhase) {
    case PHASE_DORMANT:
      return 10;

    case PHASE_GERMINATING:
      return 8;

    case PHASE_EXPANDING:
      return 12;

    case PHASE_COLLAPSING:
      return 1;
  }

  return 8;
}

void updateWorldPhaseWithInertia() {
  if (collapseStepsRemaining > 0) {
    worldPhase = PHASE_COLLAPSING;
    phaseCandidate = PHASE_COLLAPSING;
    phaseCandidateSteps = 0;
    return;
  }

  // Leaving a collapse always enters a recovery phase first.
  if (worldPhase == PHASE_COLLAPSING) {
    worldPhase =
      (activeCellCount <= 2)
        ? PHASE_DORMANT
        : PHASE_GERMINATING;

    phaseCandidate = worldPhase;
    phaseCandidateSteps = 0;

    Serial.println("COLLAPSE ENDED");
    return;
  }

  const WorldPhase desiredPhase =
    determineNaturalPhase();

  if (desiredPhase == worldPhase) {
    phaseCandidate = worldPhase;
    phaseCandidateSteps = 0;
    return;
  }

  if (desiredPhase != phaseCandidate) {
    phaseCandidate = desiredPhase;
    phaseCandidateSteps = 1;
    return;
  }

  phaseCandidateSteps++;

  if (
    phaseCandidateSteps >=
    requiredStepsForPhase(phaseCandidate)
  ) {
    worldPhase = phaseCandidate;
    phaseCandidateSteps = 0;

    Serial.print("PHASE -> ");

    switch (worldPhase) {
      case PHASE_DORMANT:
        Serial.println("DORMANT");
        break;

      case PHASE_GERMINATING:
        Serial.println("GERMINATING");
        break;

      case PHASE_EXPANDING:
        Serial.println("EXPANDING");
        break;

      case PHASE_COLLAPSING:
        Serial.println("COLLAPSING");
        break;
    }
  }
}

void performWorldStep() {
  const float entropyNormalized =
    static_cast<float>(entropy) / 100.0f;

  const bool collapsing =
    collapseStepsRemaining > 0;

  int deathsThisStep = 0;
  int birthsThisStep = 0;

  for (int y = 0; y < MATRIX_HEIGHT; ++y) {
    for (int x = 0; x < MATRIX_WIDTH; ++x) {
      const int index = cellIndex(x, y);

      const float oldEnergy =
        cells[index].energy;

      const float neighbourAverage =
        calculateNeighbourAverage(x, y);

      const float decay =
        0.058f -
        climateLight * 0.018f +
        entropyNormalized * 0.020f;

      const float diffusion =
        0.022f +
        climateLight * 0.062f +
        entropyNormalized * 0.014f;

      float newEnergy =
        oldEnergy * (1.0f - decay) +
        neighbourAverage *
          diffusion *
          (1.0f - oldEnergy);

      if (!collapsing) {
        const float lowPopulationBoost =
          (activeCellCount < 7)
            ? 0.055f
            : 0.0f;

        const float birthProbability =
          0.040f +
          climateLight * 0.115f +
          entropyNormalized * 0.035f +
          lowPopulationBoost;

        if (
          oldEnergy < 0.18f &&
          neighbourAverage > 0.16f &&
          random01() < birthProbability
        ) {
          newEnergy =
            fmaxf(
              newEnergy,
              0.50f +
              random01() * 0.40f
            );
        }

        const float mutationProbability =
          0.0025f +
          entropyNormalized * 0.0080f +
          climateLight * 0.0045f;

        if (random01() < mutationProbability) {
          newEnergy =
            fmaxf(
              newEnergy,
              0.32f +
              random01() * 0.52f
            );
        }
      } else {
        newEnergy *=
          0.68f +
          random01() * 0.14f;
      }

      newEnergy = clamp01(newEnergy);

      const bool born =
        oldEnergy < 0.20f &&
        newEnergy >= 0.35f;

      uint16_t proposedAge = 0;
      uint16_t proposedLifespan =
        cells[index].lifespan;

      if (born) {
        proposedAge = 1;
        proposedLifespan =
          static_cast<uint16_t>(
            randomInt(14, 38)
          );
      } else if (newEnergy > 0.20f) {
        proposedAge =
          cells[index].age + 1;

        if (proposedLifespan == 0) {
          proposedLifespan =
            static_cast<uint16_t>(
              randomInt(14, 38)
            );
        }
      }

      const bool weakDeath =
        oldEnergy >= 0.22f &&
        newEnergy < 0.17f;

      float ageDeathProbability = 0.0f;

      if (
        oldEnergy >= 0.20f &&
        proposedLifespan > 0 &&
        cells[index].age >= proposedLifespan
      ) {
        const int excessAge =
          static_cast<int>(cells[index].age) -
          static_cast<int>(proposedLifespan);

        ageDeathProbability =
          0.30f +
          fminf(
            0.55f,
            static_cast<float>(excessAge) * 0.075f
          );
      }

      const bool ageDeath =
        ageDeathProbability > 0.0f &&
        random01() < ageDeathProbability;

      const bool isolatedDeath =
        oldEnergy >= 0.20f &&
        cells[index].age >= 7 &&
        neighbourAverage < 0.075f &&
        random01() < 0.12f;

      const bool crowdingDeath =
        oldEnergy >= 0.20f &&
        activeCellCount >= 18 &&
        cells[index].age >= 5 &&
        random01() < 0.035f;

      const bool collapseDeath =
        collapsing &&
        oldEnergy >= 0.20f &&
        (
          newEnergy < 0.24f ||
          random01() < 0.16f
        );

      const bool died =
        !born &&
        (
          weakDeath ||
          ageDeath ||
          isolatedDeath ||
          crowdingDeath ||
          collapseDeath
        );

      nextCells[index].flash =
        cells[index].flash * 0.76f;

      if (died) {
        nextCells[index].energy = 0.0f;
        nextCells[index].age = 0;
        nextCells[index].lifespan = 0;
        nextCells[index].flash =
          fmaxf(
            nextCells[index].flash,
            0.55f
          );

        deathsThisStep++;
        totalDeathCount++;

        triggerDeathSound(x, y);
      } else {
        nextCells[index].energy = newEnergy;
        nextCells[index].age = proposedAge;
        nextCells[index].lifespan =
          proposedLifespan;

        if (born) {
          nextCells[index].flash = 1.0f;

          birthsThisStep++;
          totalBirthCount++;

          triggerBirthSound(
            x,
            y,
            newEnergy
          );
        }
      }
    }
  }

  for (int i = 0; i < MATRIX_PIXELS; ++i) {
    cells[i] = nextCells[i];
  }

  worldStepCounter++;

  updateWorldStatistics();
  updateWorldPhaseWithInertia();

  const float totalEnergy =
    averageWorldEnergy *
    static_cast<float>(MATRIX_PIXELS);

  if (!collapsing) {
    const bool overcrowded =
      activeCellCount >= 21 ||
      totalEnergy > 16.0f;

    if (overcrowded) {
      overcrowdedSteps++;
    } else {
      overcrowdedSteps = 0;
    }

    const bool sustainedOvercrowding =
      overcrowdedSteps >= 10;

    const bool oldWorld =
      worldStepCounter >= forcedCollapseStep;

    if (sustainedOvercrowding || oldWorld) {
      collapseStepsRemaining =
        randomInt(12, 22);

      overcrowdedSteps = 0;

      worldPhase = PHASE_COLLAPSING;
      phaseCandidate = PHASE_COLLAPSING;
      phaseCandidateSteps = 0;

      photonicPulse =
        fmaxf(photonicPulse, 1.0f);

      Serial.print("COLLAPSE | DURATION STEPS: ");
      Serial.println(collapseStepsRemaining);
    }
  } else {
    collapseStepsRemaining--;
  }

  if (birthsThisStep > 0 || deathsThisStep > 0) {
    Serial.print("STEP EVENTS | BIRTHS: ");
    Serial.print(birthsThisStep);
    Serial.print(" | DEATHS: ");
    Serial.println(deathsThisStep);
  }

  if (
    collapseStepsRemaining == 0 &&
    activeCellCount == 0
  ) {
    seedWorld();
  }
}

uint32_t calculateWorldStepInterval() {
  const float entropyNormalized =
    static_cast<float>(entropy) / 100.0f;

  // Approximately 1.0–2.4 seconds per world step in normal use,
  // instead of the previous 0.1–0.7 second range.
  float interval =
    2200.0f -
    climateLight * 950.0f -
    entropyNormalized * 250.0f;

  if (worldPhase == PHASE_DORMANT) {
    interval *= 1.12f;
  } else if (worldPhase == PHASE_COLLAPSING) {
    interval *= 0.95f;
  }

  if (interval < 850.0f) {
    interval = 850.0f;
  }

  if (interval > 2500.0f) {
    interval = 2500.0f;
  }

  return static_cast<uint32_t>(interval);
}

// =============================================================================
// PHOTONIC ORGAN
// =============================================================================

void configurePhotonicOrgan() {
  pinMode(PIN_PHOTONIC_LED, OUTPUT);

  if (!ledcAttach(
          PIN_PHOTONIC_LED,
          PHOTONIC_PWM_FREQUENCY,
          PHOTONIC_PWM_RESOLUTION_BITS)) {
    haltWithError(
      "Photonic Organ PWM initialization failed."
    );
  }

  ledcWrite(PIN_PHOTONIC_LED, 0);
}

void updatePhotonicOrgan() {
  const float activeNormalized =
    static_cast<float>(activeCellCount) /
    static_cast<float>(MATRIX_PIXELS);

  const float entropyNormalized =
    static_cast<float>(entropy) / 100.0f;

  // The complete LED cycle now lasts roughly 7–20 seconds,
  // depending on climate and entropy.
  const float cyclesPerSecond =
    0.035f +
    climateLight * 0.090f +
    entropyNormalized * 0.035f;

  photonicPhase +=
    TWO_PI_F *
    cyclesPerSecond *
    (
      static_cast<float>(
        PHOTONIC_UPDATE_INTERVAL_MS
      ) /
      1000.0f
    );

  wrapPhase(photonicPhase);

  const float rawBreath =
    0.5f +
    0.5f * sinf(photonicPhase);

  const int breathLevel =
    clampInt(
      static_cast<int>(rawBreath * 4.0f),
      0,
      3
    );

  const float steppedBreath =
    static_cast<float>(breathLevel) /
    3.0f;

  float phaseBase = 0.0f;
  float phaseBreathDepth = 0.0f;

  switch (worldPhase) {
    case PHASE_DORMANT:
      phaseBase = 0.00f;
      phaseBreathDepth = 0.18f;
      break;

    case PHASE_GERMINATING:
      phaseBase = 0.05f;
      phaseBreathDepth = 0.40f;
      break;

    case PHASE_EXPANDING:
      phaseBase = 0.14f;
      phaseBreathDepth = 0.56f;
      break;

    case PHASE_COLLAPSING:
      phaseBase = 0.02f;
      phaseBreathDepth = 0.40f;
      break;
  }

  float target =
    phaseBase +
    steppedBreath * phaseBreathDepth +
    averageWorldEnergy * 0.20f +
    activeNormalized * 0.12f;

  if (worldPhase == PHASE_COLLAPSING) {
    const int collapseLevel =
      randomInt(0, 4);

    target +=
      (
        static_cast<float>(collapseLevel) /
        3.0f
      ) *
      0.28f;
  }

  target +=
    clamp01(photonicPulse) * 0.58f;

  target = clamp01(target);

  const int targetLevel =
    clampInt(
      static_cast<int>(
        roundf(target * 4.0f)
      ),
      0,
      4
    );

  photonicTargetBrightness =
    static_cast<float>(targetLevel) /
    4.0f;

  photonicBrightness +=
    (
      photonicTargetBrightness -
      photonicBrightness
    ) *
    0.72f;

  photonicPulse *= 0.84f;

  if (photonicPulse < 0.001f) {
    photonicPulse = 0.0f;
  }

  const float perceptualBrightness =
    powf(
      clamp01(photonicBrightness),
      0.45f
    );

  photonicDuty =
    static_cast<uint8_t>(
      perceptualBrightness *
      static_cast<float>(
        PHOTONIC_PWM_MAX
      )
    );

  ledcWrite(
    PIN_PHOTONIC_LED,
    photonicDuty
  );
}

// =============================================================================
// LIGHT SENSOR
// =============================================================================

void calibrateLightSensor() {
  // Calibration must happen with the sensor uncovered,
  // in normal room light, and with the Photonic Organ switched off.
  ledcWrite(PIN_PHOTONIC_LED, 0);

  delay(LIGHT_BASELINE_SETTLE_MS);

  uint32_t sum = 0;

  for (
    int i = 0;
    i < LIGHT_BASELINE_SAMPLES;
    ++i
  ) {
    sum += analogRead(PIN_LIGHT_SENSOR);
    delay(4);
  }

  ambientLightBaseline =
    static_cast<float>(sum) /
    static_cast<float>(
      LIGHT_BASELINE_SAMPLES
    );

  rawLightValue =
    analogRead(PIN_LIGHT_SENSOR);

  effectiveLightValue = 0.0f;
  smoothedLight = 0.0f;
  climateLight = 0.0f;

  Serial.print("LIGHT BASELINE: ");
  Serial.println(ambientLightBaseline, 1);
}

void updateLightSensor() {
  rawLightValue =
    analogRead(PIN_LIGHT_SENSOR);

  effectiveLightValue =
    static_cast<float>(rawLightValue) -
    ambientLightBaseline -
    static_cast<float>(LIGHT_DEADBAND);

  if (effectiveLightValue < 0.0f) {
    effectiveLightValue = 0.0f;
  }

  float normalized =
    effectiveLightValue /
    LIGHT_ACTIVE_SPAN;

  normalized =
    clamp01(normalized);

  // Values just above the ambient baseline remain near darkness.
  // Medium and strong LED levels become progressively expressive.
  normalized =
    powf(
      normalized,
      LIGHT_CURVE_EXPONENT
    );

  smoothedLight +=
    (
      normalized -
      smoothedLight
    ) *
    LIGHT_SMOOTHING;

  climateLight =
    clamp01(smoothedLight);
}

// =============================================================================
// MATRIX RENDERING
// =============================================================================

uint8_t colorComponent(float value) {
  value = clamp01(value);

  return static_cast<uint8_t>(value * 255.0f);
}

void renderMatrix() {
  for (int y = 0; y < MATRIX_HEIGHT; ++y) {
    for (int x = 0; x < MATRIX_WIDTH; ++x) {
      const int index = cellIndex(x, y);

      const float energy =
        clamp01(
          cells[index].energy +
          cells[index].flash * 0.45f
        );

      float red = 0.0f;
      float green = 0.0f;
      float blue = 0.0f;

      switch (worldPhase) {
        case PHASE_DORMANT:
          red = energy * 0.05f;
          green = energy * 0.18f;
          blue = energy * 0.70f;
          break;

        case PHASE_GERMINATING:
          red = energy * 0.08f;
          green = energy * 0.70f;
          blue = energy * 0.38f;
          break;

        case PHASE_EXPANDING:
          red = energy * 0.85f;
          green = energy * 0.42f;
          blue = energy * 0.08f;
          break;

        case PHASE_COLLAPSING:
          red = energy * 0.90f;
          green = energy * 0.04f;
          blue = energy * 0.38f;
          break;
      }

      if (cells[index].flash > 0.25f) {
        red += cells[index].flash * 0.30f;
        green += cells[index].flash * 0.30f;
        blue += cells[index].flash * 0.30f;
      }

      matrix.setPixelColor(
        index,
        matrix.Color(
          colorComponent(red),
          colorComponent(green),
          colorComponent(blue)
        )
      );
    }
  }

  matrix.show();
}

// =============================================================================
// AUDIO ENGINE
// =============================================================================

void updateVoiceEnvelope(Voice& voice) {
  if (voice.attacking) {
    voice.envelope += voice.attackStep;

    if (voice.envelope >= 1.0f) {
      voice.envelope = 1.0f;
      voice.attacking = false;
    }
  } else {
    voice.envelope *=
      voice.decayMultiplier;

    if (voice.envelope < 0.0005f) {
      voice.envelope = 0.0f;
      voice.active = false;
    }
  }
}

float generateVoiceSample(Voice& voice) {
  updateVoiceEnvelope(voice);

  if (!voice.active) {
    return 0.0f;
  }

  const float incrementA =
    TWO_PI_F *
    voice.frequency /
    static_cast<float>(SAMPLE_RATE);

  const float detune =
    1.002f +
    voice.brightness * 0.008f;

  const float incrementB =
    TWO_PI_F *
    voice.frequency *
    detune /
    static_cast<float>(SAMPLE_RATE);

  const float sine =
    sinf(voice.phaseA);

  const float triangle =
    triangleWave(voice.phaseB);

  const float harmonic =
    sinf(voice.phaseA * 2.0f);

  const float noise =
    random01() * 2.0f - 1.0f;

  voice.phaseA += incrementA;
  voice.phaseB += incrementB;

  wrapPhase(voice.phaseA);
  wrapPhase(voice.phaseB);

  const float tonalSignal =
    sine * 0.60f +
    triangle * 0.28f +
    harmonic *
      0.12f *
      voice.brightness;

  const float mixedSignal =
    tonalSignal *
      (1.0f - voice.noiseAmount) +
    noise *
      voice.noiseAmount;

  return mixedSignal *
         voice.envelope *
         voice.gain *
         0.16f;
}

void generateStereoSample(
  float& left,
  float& right
) {
  left = 0.0f;
  right = 0.0f;

  for (int i = 0; i < MAX_VOICES; ++i) {
    Voice& voice = voices[i];

    if (!voice.active) {
      continue;
    }

    const float sample =
      generateVoiceSample(voice);

    const float leftGain =
      0.30f +
      (1.0f - voice.pan) * 0.70f;

    const float rightGain =
      0.30f +
      voice.pan * 0.70f;

    left += sample * leftGain;
    right += sample * rightGain;
  }

  // Glide between E-minor and A-minor drone targets.
  droneFrequencyA +=
    (
      targetDroneFrequencyA -
      droneFrequencyA
    ) *
    DRONE_GLIDE_COEFFICIENT;

  droneFrequencyB +=
    (
      targetDroneFrequencyB -
      droneFrequencyB
    ) *
    DRONE_GLIDE_COEFFICIENT;

  const float droneAmplitude =
    averageWorldEnergy *
    (
      0.015f +
      (1.0f - climateLight) *
      0.025f
    );

  const float droneA =
    sinf(dronePhaseA);

  const float droneB =
    sinf(dronePhaseB);

  dronePhaseA +=
    TWO_PI_F *
    droneFrequencyA /
    static_cast<float>(SAMPLE_RATE);

  dronePhaseB +=
    TWO_PI_F *
    droneFrequencyB /
    static_cast<float>(SAMPLE_RATE);

  wrapPhase(dronePhaseA);
  wrapPhase(dronePhaseB);

  left +=
    (
      droneA * 0.70f +
      droneB * 0.30f
    ) *
    droneAmplitude;

  right +=
    (
      droneA * 0.30f +
      droneB * 0.70f
    ) *
    droneAmplitude;

  const float filterCoefficient =
    0.055f +
    climateLight * 0.38f;

  filteredLeft +=
    (
      left -
      filteredLeft
    ) *
    filterCoefficient;

  filteredRight +=
    (
      right -
      filteredRight
    ) *
    filterCoefficient;

  left = filteredLeft;
  right = filteredRight;

  left =
    left /
    (1.0f + fabsf(left));

  right =
    right /
    (1.0f + fabsf(right));
}

void writeAudioBuffer() {
  for (
    size_t frame = 0;
    frame < FRAMES_PER_BUFFER;
    ++frame
  ) {
    float left = 0.0f;
    float right = 0.0f;

    generateStereoSample(
      left,
      right
    );

    audioBuffer[frame * 2] =
      static_cast<int16_t>(
        left * MASTER_AMPLITUDE
      );

    audioBuffer[frame * 2 + 1] =
      static_cast<int16_t>(
        right * MASTER_AMPLITUDE
      );
  }

  const size_t written =
    audioI2S.write(
      reinterpret_cast<uint8_t*>(
        audioBuffer
      ),
      sizeof(audioBuffer)
    );

  if (written != sizeof(audioBuffer)) {
    haltWithError(
      "Incomplete I2S buffer write."
    );
  }
}

// =============================================================================
// DAC INITIALIZATION
// =============================================================================

void hardwareResetCodec() {
  pinMode(PIN_DAC_RESET, OUTPUT);

  digitalWrite(PIN_DAC_RESET, LOW);
  delay(100);

  digitalWrite(PIN_DAC_RESET, HIGH);
  delay(100);
}

void configureCodec() {
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  Wire.setClock(100000);

  if (!codec.begin(DAC_ADDRESS, &Wire)) {
    haltWithError("Codec not detected.");
  }

  if (!codec.reset()) {
    haltWithError("Codec software reset failed.");
  }

  delay(20);

  if (!codec.setCodecInterface(
          TLV320DAC3100_FORMAT_I2S,
          TLV320DAC3100_DATA_LEN_16)) {
    haltWithError("Codec interface configuration failed.");
  }

  if (!codec.setCodecClockInput(
          TLV320DAC3100_CODEC_CLKIN_PLL) ||
      !codec.setPLLClockInput(
          TLV320DAC3100_PLL_CLKIN_BCLK)) {
    haltWithError("Codec clock configuration failed.");
  }

  if (!codec.setPLLValues(1, 2, 32, 0)) {
    haltWithError("PLL configuration failed.");
  }

  if (!codec.setNDAC(true, 8) ||
      !codec.setMDAC(true, 2) ||
      !codec.setDOSR(128)) {
    haltWithError("DAC divider configuration failed.");
  }

  if (!codec.setDACProcessingBlock(1)) {
    haltWithError("DAC processing block failed.");
  }

  if (!codec.powerPLL(true)) {
    haltWithError("PLL power-up failed.");
  }

  if (!codec.setDACDataPath(
          true,
          true,
          TLV320_DAC_PATH_NORMAL,
          TLV320_DAC_PATH_NORMAL,
          TLV320_VOLUME_STEP_1SAMPLE)) {
    haltWithError("DAC data path configuration failed.");
  }

  if (!codec.configureAnalogInputs(
          TLV320_DAC_ROUTE_MIXER,
          TLV320_DAC_ROUTE_MIXER,
          false,
          false,
          false,
          false)) {
    haltWithError("DAC routing configuration failed.");
  }

  if (!codec.enableSpeaker(false)) {
    haltWithError("Speaker disable failed.");
  }

  if (!codec.configureHeadphonePop()) {
    haltWithError("Headphone pop configuration failed.");
  }

  if (!codec.configureHeadphoneDriver(
          true,
          true,
          TLV320_HP_COMMON_1_35V,
          false)) {
    haltWithError("Headphone driver configuration failed.");
  }

  if (!codec.setHPLVolume(true, 0) ||
      !codec.setHPRVolume(true, 0) ||
      !codec.configureHPL_PGA(0, true) ||
      !codec.configureHPR_PGA(0, true)) {
    haltWithError("Headphone output configuration failed.");
  }

  if (!codec.setChannelVolume(false, -6.0f) ||
      !codec.setChannelVolume(true, -6.0f)) {
    haltWithError("Codec volume configuration failed.");
  }

  if (!codec.setDACVolumeControl(
          true,
          true,
          TLV320_VOL_INDEPENDENT)) {
    haltWithError("Codec mute failed.");
  }
}

void configureI2S() {
  audioI2S.setPins(
    PIN_I2S_BCLK,
    PIN_I2S_WS,
    PIN_I2S_DOUT,
    -1,
    -1
  );

  if (!audioI2S.begin(
          I2S_MODE_STD,
          SAMPLE_RATE,
          I2S_DATA_BIT_WIDTH_16BIT,
          I2S_SLOT_MODE_STEREO)) {
    haltWithError("I2S initialization failed.");
  }
}

void sendStartupSilence() {
  memset(audioBuffer, 0, sizeof(audioBuffer));

  for (int i = 0; i < 8; ++i) {
    const size_t written = audioI2S.write(
      reinterpret_cast<uint8_t*>(audioBuffer),
      sizeof(audioBuffer)
    );

    if (written != sizeof(audioBuffer)) {
      haltWithError("Startup I2S write failed.");
    }
  }
}

// =============================================================================
// DIAGNOSTICS
// =============================================================================

const char* phaseName(WorldPhase phase) {
  switch (phase) {
    case PHASE_DORMANT:
      return "DORMANT";

    case PHASE_GERMINATING:
      return "GERMINATING";

    case PHASE_EXPANDING:
      return "EXPANDING";

    case PHASE_COLLAPSING:
      return "COLLAPSING";
  }

  return "UNKNOWN";
}

void printDiagnostics() {
  Serial.print("PHASE: ");
  Serial.print(phaseName(worldPhase));

  Serial.print(" | TARGET: ");
  Serial.print(phaseName(phaseCandidate));

  Serial.print("/");
  Serial.print(phaseCandidateSteps);

  Serial.print(" | CELLS: ");
  Serial.print(activeCellCount);

  Serial.print(" | ENERGY: ");
  Serial.print(averageWorldEnergy, 2);

  Serial.print(" | STEP MS: ");
  Serial.print(calculateWorldStepInterval());

  Serial.print(" | LIGHT RAW: ");
  Serial.print(rawLightValue);

  Serial.print(" | BASE: ");
  Serial.print(ambientLightBaseline, 0);

  Serial.print(" | EFFECTIVE: ");
  Serial.print(effectiveLightValue, 0);

  Serial.print(" | CLIMATE: ");
  Serial.print(climateLight, 2);

  Serial.print(" | PHOTON: ");
  Serial.print(photonicDuty);

  Serial.print(" | HARMONY: ");
  Serial.print(
    HARMONY_NAMES[currentHarmonyIndex]
  );

  Serial.print(" | NEXT NOTE MS: ");

  const uint32_t now =
    millis();

  Serial.print(
    (nextMetabolicNoteAt > now)
      ? (nextMetabolicNoteAt - now)
      : 0
  );

  Serial.print(" | BIRTHS: ");
  Serial.print(totalBirthCount);

  Serial.print(" | DEATHS: ");
  Serial.print(totalDeathCount);

  Serial.print(" | ENTROPY: ");
  Serial.println(entropy);
}

// =============================================================================
// ARDUINO LIFECYCLE
// =============================================================================

void setup() {
  Serial.begin(115200);
  delay(1500);

  Serial.println();
  Serial.println("==============================");
  Serial.println("STRATA v0.5.2");
  Serial.println("SLOW AUTONOMOUS CELLULAR SYNTH");
  Serial.println("==============================");

  randomState = esp_random();

  analogReadResolution(12);

  pinMode(PIN_LIGHT_SENSOR, INPUT);
  configurePhotonicOrgan();

  matrix.begin();
  matrix.setBrightness(
    MATRIX_BRIGHTNESS
  );
  matrix.clear();
  matrix.show();

  // Keep the sensor uncovered and the room lighting normal during boot.
  // This ambient reading is treated as darkness for the internal climate.
  calibrateLightSensor();

  hardwareResetCodec();
  configureCodec();
  configureI2S();
  sendStartupSilence();

  if (!codec.setDACVolumeControl(
          false,
          false,
          TLV320_VOL_INDEPENDENT)) {
    haltWithError(
      "DAC unmute failed."
    );
  }

  // Short pulse confirms that the Photonic Organ is connected.
  ledcWrite(
    PIN_PHOTONIC_LED,
    PHOTONIC_PWM_MAX
  );

  delay(250);

  ledcWrite(
    PIN_PHOTONIC_LED,
    0
  );

  photonicBrightness = 0.0f;
  photonicTargetBrightness = 0.0f;
  photonicDuty = 0;

  currentHarmonyIndex = 0;
  droneFrequencyA =
    HARMONY_DRONE_ROOT_HZ[0];

  droneFrequencyB =
    HARMONY_DRONE_FIFTH_HZ[0];

  targetDroneFrequencyA =
    droneFrequencyA;

  targetDroneFrequencyB =
    droneFrequencyB;

  seedWorld();
  scheduleNextMetabolicNote(millis());
  renderMatrix();

  Serial.println("READY");
  Serial.println(
    "Ambient light calibrated as climate zero"
  );
  Serial.println(
    "World evolution remains approximately 1–2.5 s per step"
  );
  Serial.println(
    "Phase changes require sustained conditions"
  );
  Serial.println(
    "35% of cell deaths are audible at 12% voice gain"
  );
  Serial.println(
    "Harmony ping-pong: E minor pentatonic <-> A minor pentatonic"
  );
  Serial.println(
    "Metabolic notes run continuously at phase-dependent density"
  );
  Serial.println(
    "Cells have finite lifespans plus isolation and crowding mortality"
  );
  Serial.println(
    "Every death changes harmony; 35% also request white noise"
  );
  Serial.println(
    "Three protected death voices preserve complete decay tails"
  );
}

void loop() {
  static uint32_t lastLightRead = 0;
  static uint32_t lastPhotonicUpdate = 0;
  static uint32_t lastWorldStep = 0;
  static uint32_t lastMatrixUpdate = 0;
  static uint32_t lastDiagnostic = 0;

  const uint32_t now = millis();

  if (
    now - lastLightRead >=
    LIGHT_READ_INTERVAL_MS
  ) {
    lastLightRead = now;
    updateLightSensor();
  }

  if (
    now - lastPhotonicUpdate >=
    PHOTONIC_UPDATE_INTERVAL_MS
  ) {
    lastPhotonicUpdate = now;
    updatePhotonicOrgan();
  }

  if (
    now - lastWorldStep >=
    calculateWorldStepInterval()
  ) {
    lastWorldStep = now;
    performWorldStep();
  }

  triggerMetabolicNote();

  if (
    now - lastMatrixUpdate >=
    MATRIX_UPDATE_INTERVAL_MS
  ) {
    lastMatrixUpdate = now;
    renderMatrix();
  }

  if (
    now - lastDiagnostic >=
    DIAGNOSTIC_INTERVAL_MS
  ) {
    lastDiagnostic = now;
    printDiagnostics();
  }

  writeAudioBuffer();
}
