#include <Wire.h>
#include <WiFi.h>
#include <Adafruit_PWMServoDriver.h>

Adafruit_PWMServoDriver pwm(0x40);

// =================================================
// SERVO SETTINGS
// =================================================
#define SERVOMIN 150
#define SERVOMAX 600

// =================================================
// GAIT ANGLES
// =================================================
#define LIFT       60
#define FORWARD    30
#define BACKWARD   0

// =================================================
// SPEED
// =================================================
#define MOVE_DELAY   3
#define LIFT_DELAY   200
#define STEP_DELAY   150
#define RESET_DELAY  200

// =================================================
// ARM SETTINGS - ADDED
// =================================================
#define ARM12_BASE_CH       12
#define ARM13_SHOULDER_CH   13

#define ARM12_HOME_ANGLE    125
#define ARM12_CUT_ANGLE     55
#define ARM13_FIXED_ANGLE   55

const unsigned long CUT_HOLD_MS = 1500;

// =================================================
// TB6612FNG CUTTER MOTOR PINS (ESP32)
// =================================================
#define CUTTER_STBY 33
#define CUTTER_PWMA 25
#define CUTTER_AIN1 26
#define CUTTER_AIN2 27

const int CUTTER_PWM_VALUE = 200; // analogWrite range: 0-255
const unsigned long CUTTER_MAX_RUN_MS = 2000; // hard software run-time limit

bool cutterMotorActive = false;
unsigned long cutterStartTime = 0;

bool cuttingArmActive = false;
bool armReturnPending = false;
bool armCycleTriggered = false;
bool resumeAfterArm = false;

unsigned long armCutStartTime = 0;

// =================================================
// WI-FI SETTINGS
// =================================================
const char* WIFI_SSID = "YOUR_WIFI_SSID";
const char* WIFI_PASSWORD = "YOUR_WIFI_PASSWORD";

WiFiServer server(80);
WiFiClient piClient;

String tcpBuffer = "";

bool serverStarted = false;
bool wifiConnecting = false;
bool piClientWasConnected = false;

unsigned long lastWiFiAttempt = 0;
unsigned long wifiConnectStarted = 0;
unsigned long lastPiMessage = 0;

const unsigned long WIFI_CONNECT_TIMEOUT = 15000;
const unsigned long WIFI_RETRY_INTERVAL = 10000;
const unsigned long PI_HEARTBEAT_TIMEOUT = 3000;

// =================================================
// COMMAND CONTROL
// =================================================
enum RobotCommand {
  CMD_STOP,
  CMD_FORWARD,
  CMD_BACKWARD,
  CMD_LEFT,
  CMD_RIGHT
};

RobotCommand currentCommand = CMD_STOP;
bool stopRequested = false;

// NEW: one-cycle forward mode
bool singleStepMode = false;

// Forward declaration for C++ compilers / PlatformIO
void sendReply(const String& message);

// =================================================
// SERVO FUNCTION
// =================================================
void setServo(uint8_t ch, int angle)
{
  angle = constrain(angle, 0, 180);
  int pulse = map(angle, 0, 180, SERVOMIN, SERVOMAX);
  pwm.setPWM(ch, 0, pulse);
}

// =================================================
// TB6612FNG CUTTER MOTOR CONTROL
// =================================================
void setupCutterMotor()
{
  pinMode(CUTTER_STBY, OUTPUT);
  pinMode(CUTTER_PWMA, OUTPUT);
  pinMode(CUTTER_AIN1, OUTPUT);
  pinMode(CUTTER_AIN2, OUTPUT);

  // Keep driver disabled during startup.
  digitalWrite(CUTTER_STBY, LOW);
  digitalWrite(CUTTER_AIN1, LOW);
  digitalWrite(CUTTER_AIN2, LOW);
  analogWrite(CUTTER_PWMA, 0);
  cutterMotorActive = false;
}

void cutterOn()
{
  digitalWrite(CUTTER_STBY, HIGH);
  digitalWrite(CUTTER_AIN1, HIGH);
  digitalWrite(CUTTER_AIN2, LOW);
  analogWrite(CUTTER_PWMA, CUTTER_PWM_VALUE);

  cutterMotorActive = true;
  cutterStartTime = millis();
  Serial.println("CUTTER: Motor ON (automatic timeout armed)");
}

void cutterOff()
{
  analogWrite(CUTTER_PWMA, 0);
  digitalWrite(CUTTER_AIN1, LOW);
  digitalWrite(CUTTER_AIN2, LOW);
  digitalWrite(CUTTER_STBY, LOW);

  cutterMotorActive = false;
}

void updateCutterSafety()
{
  if (cutterMotorActive &&
      millis() - cutterStartTime >= CUTTER_MAX_RUN_MS) {
    cutterOff();
    Serial.println("CUTTER SAFETY: 2-second runtime limit reached; motor OFF");
    sendReply("OK: CUTTER AUTO-OFF");
  }
}

// =================================================
// ARM HOME - ADDED
// =================================================
void armHome()
{
  setServo(ARM12_BASE_CH, ARM12_HOME_ANGLE);
  setServo(ARM13_SHOULDER_CH, ARM13_FIXED_ANGLE);

  cuttingArmActive = false;
  armReturnPending = false;

  Serial.println("ARM: Returned to HOME");
  Serial.println("ARM12 Base = 125 degrees");
  Serial.println("ARM13 Shoulder = 55 degrees");

  sendReply("OK: ARM RETURNED HOME");
}

// =================================================
// AUTOMATIC ARM ACTIVATION - ADDED
// =================================================
void activateCuttingArm()
{
  // Stop gait and hold the current leg commands
  currentCommand = CMD_STOP;
  stopRequested = true;
  singleStepMode = false;
  resumeAfterArm = false;

  // Keep shoulder at its fixed angle
  setServo(ARM13_SHOULDER_CH, ARM13_FIXED_ANGLE);

  // Move base to cutting position
  setServo(ARM12_BASE_CH, ARM12_CUT_ANGLE);

  // Run cutter only during this short automatic cut window.
  cutterOn();

  cuttingArmActive = true;
  armCycleTriggered = true;
  armReturnPending = true;
  armCutStartTime = millis();

  Serial.println("WEED DETECTED: Gait halted");
  Serial.println("ARM12: Moved to 55 degrees");
  Serial.println("ARM13: Fixed at 55 degrees");
  Serial.println("ARM will return home automatically");
}

// =================================================
// AUTOMATIC ARM RETURN - ADDED
// =================================================
void updateArmSequence()
{
  if (!armReturnPending) return;

  if (millis() - armCutStartTime >= CUT_HOLD_MS) {

    // Stop the cutter before returning the arm.
    cutterOff();

    // Return base to home position
    setServo(ARM12_BASE_CH, ARM12_HOME_ANGLE);

    // Shoulder remains fixed
    setServo(ARM13_SHOULDER_CH, ARM13_FIXED_ANGLE);

    cuttingArmActive = false;
    armReturnPending = false;

    Serial.println("ARM: Automatic return complete");
    sendReply("OK: ARM RETURNED HOME");

    // Resume forward only if Pi requested F
    // while the arm was returning home.
    if (resumeAfterArm) {
      resumeAfterArm = false;
      armCycleTriggered = false;

      currentCommand = CMD_FORWARD;
      stopRequested = false;
      singleStepMode = false;

      Serial.println("COMMAND: FORWARD RESUMED");
      sendReply("OK: FORWARD RESUMED");
    }
  }
}

// =================================================
// SAFE GAIT HALT
// =================================================
void haltGait(const char* reason)
{
  cutterOff();
  currentCommand = CMD_STOP;
  stopRequested = true;
  singleStepMode = false;

  Serial.print("FAILSAFE: ");
  Serial.println(reason);
}

// =================================================
// HALT: HOLD CURRENT COMMANDED POSITIONS
// =================================================
void stopGaitHoldPosition()
{
  cutterOff();
  currentCommand = CMD_STOP;
  stopRequested = true;
  singleStepMode = false;
  resumeAfterArm = false;

  Serial.println(
    "HALT: Gait stopped; current servo commands held."
  );
}

// =================================================
// ORIGINAL STOP: COMMAND ALL SERVOS TO 0 DEGREES
// =================================================
void stopAllServos()
{
  cutterOff();
  currentCommand = CMD_STOP;
  stopRequested = true;
  singleStepMode = false;
  resumeAfterArm = false;

  Serial.println("STOP: Moving all servos to 0 degrees");

  for (int i = 0; i < 12; i++) {
    setServo(i, 0);
  }

  Serial.println("All servos commanded to 0 degrees");
}

// =================================================
// SEND TCP REPLY
// =================================================
void sendReply(const String& message)
{
  if (piClient && piClient.connected()) {
    piClient.println(message);
  }
}

// =================================================
// PROCESS COMMAND
// =================================================
void processCommand(String cmd)
{
  cmd.trim();
  cmd.toUpperCase();

  if (cmd.length() == 0) return;

  // Heartbeat
  if (cmd == "PING") {
    sendReply("PONG");
    return;
  }

  // Status
  if (cmd == "STATUS") {
    sendReply("ESP32 ONLINE");
    return;
  }

  // Weed detection event + automatic arm sequence
  if (cmd == "WEED_DETECTED" || cmd == "CUT_SEQUENCE") {
    Serial.println("EVENT RECEIVED: WEED_DETECTED / CUT_SEQUENCE");

    if (!armCycleTriggered && !armReturnPending) {
      activateCuttingArm();
      sendReply("OK: WEED_DETECTED; ARM ACTIVATED");
    }
    else {
      Serial.println("Arm cycle already triggered");
      sendReply("OK: ARM CYCLE ALREADY ACTIVE");
    }

    return;
  }

  // Manual cutter commands are accepted only while gait is stopped.
  // CUT_ON has a hard 2-second software timeout.
  if (cmd == "CUT_ON") {
    if (currentCommand != CMD_STOP || armReturnPending) {
      sendReply("ERR: ROBOT BUSY");
      return;
    }
    cutterOn();
    sendReply("OK: CUTTER ON (2-second limit)");
    return;
  }

  if (cmd == "CUT_OFF") {
    cutterOff();
    sendReply("OK: CUTTER OFF");
    return;
  }

  // NEW: one forward gait cycle only
  if (cmd == "STEP_ONCE") {
    if (currentCommand != CMD_STOP || armReturnPending) {
      Serial.println("STEP_ONCE rejected: robot busy");
      sendReply("ERR: ROBOT BUSY");
      return;
    }

    singleStepMode = true;
    stopRequested = false;
    currentCommand = CMD_FORWARD;

    Serial.println("COMMAND: STEP_ONCE");
    sendReply("OK: STEP_ONCE");
    return;
  }

  // Stop gait and hold current commanded positions
  if (cmd == "HALT") {
    stopGaitHoldPosition();
    sendReply("OK: HALT");
    return;
  }

  // Continuous forward
  if (cmd == "F" || cmd == "FORWARD") {

    // Don't move legs while the arm is returning
    if (armReturnPending) {
      resumeAfterArm = true;
      currentCommand = CMD_STOP;
      stopRequested = true;
      singleStepMode = false;

      Serial.println("FORWARD queued until arm returns home");
      sendReply("OK: FORWARD QUEUED");
      return;
    }

    singleStepMode = false;
    currentCommand = CMD_FORWARD;
    stopRequested = false;
    armCycleTriggered = false;
    resumeAfterArm = false;

    Serial.println("COMMAND: FORWARD");
    sendReply("OK: FORWARD");
  }

  // Backward
  else if (cmd == "B" || cmd == "BACKWARD") {
    if (armReturnPending) {
      sendReply("ERR: ARM RETURNING HOME");
      return;
    }

    singleStepMode = false;
    currentCommand = CMD_BACKWARD;
    stopRequested = false;

    Serial.println("COMMAND: BACKWARD");
    sendReply("OK: BACKWARD");
  }

  // Left
  else if (cmd == "L" || cmd == "LEFT") {
    if (armReturnPending) {
      sendReply("ERR: ARM RETURNING HOME");
      return;
    }

    singleStepMode = false;
    currentCommand = CMD_LEFT;
    stopRequested = false;

    Serial.println("COMMAND: LEFT");
    sendReply("OK: LEFT");
  }

  // Right
  else if (cmd == "R" || cmd == "RIGHT") {
    if (armReturnPending) {
      sendReply("ERR: ARM RETURNING HOME");
      return;
    }

    singleStepMode = false;
    currentCommand = CMD_RIGHT;
    stopRequested = false;

    Serial.println("COMMAND: RIGHT");
    sendReply("OK: RIGHT");
  }

  // Original STOP
  else if (cmd == "S" || cmd == "STOP") {
    stopAllServos();
    sendReply("OK: STOP");
  }

  else {
    Serial.print("Unknown command: ");
    Serial.println(cmd);
    sendReply("ERROR: Unknown command");
  }
}

// =================================================
// START WI-FI CONNECTION
// =================================================
void startWiFiConnection()
{
  Serial.println("Starting Wi-Fi connection attempt...");

  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  wifiConnecting = true;
  wifiConnectStarted = millis();
  lastWiFiAttempt = millis();
}

// =================================================
// WI-FI MANAGEMENT + FAILSAFE
// =================================================
void maintainWiFi()
{
  if (WiFi.status() == WL_CONNECTED) {
    wifiConnecting = false;

    if (!serverStarted) {
      server.begin();
      server.setNoDelay(true);
      serverStarted = true;

      Serial.println("Wi-Fi connected!");

      Serial.print("ESP32 IP: ");
      Serial.println(WiFi.localIP());

      Serial.println("TCP server started on port 80");
    }

    return;
  }

  if (currentCommand != CMD_STOP) {
    haltGait("Wi-Fi lost; gait halted.");
  }

  if (piClientWasConnected) {
    piClientWasConnected = false;
    tcpBuffer = "";
    piClient.stop();
  }

  if (serverStarted) {
    server.end();
    serverStarted = false;
  }

  if (wifiConnecting) {
    if (millis() - wifiConnectStarted <
        WIFI_CONNECT_TIMEOUT) {
      return;
    }

    Serial.println("Wi-Fi connection timed out.");

    WiFi.disconnect(false, false);

    wifiConnecting = false;
    lastWiFiAttempt = millis();

    Serial.println("Retrying Wi-Fi in 10 seconds.");
    return;
  }

  if (millis() - lastWiFiAttempt >= WIFI_RETRY_INTERVAL) {
    startWiFiConnection();
  }
}

// =================================================
// READ SERIAL + TCP COMMANDS
// =================================================
void readCommand()
{
  // USB Serial commands
  while (Serial.available()) {
    String cmd = Serial.readStringUntil('\n');
    processCommand(cmd);
  }

  maintainWiFi();

  // Detect disconnected Pi client
  if (piClientWasConnected && !piClient.connected()) {
    piClientWasConnected = false;
    tcpBuffer = "";

    haltGait("Pi disconnected; gait halted.");
    piClient.stop();

    Serial.println(
      "Waiting for Raspberry Pi to reconnect..."
    );
  }

  // Accept a new Pi TCP connection
  if (serverStarted &&
      (!piClient || !piClient.connected())) {

    WiFiClient incoming = server.available();

    if (incoming) {
      piClient = incoming;
      piClient.setNoDelay(true);

      piClientWasConnected = true;
      lastPiMessage = millis();
      tcpBuffer = "";

      Serial.println("Raspberry Pi connected via Wi-Fi");

      piClient.println("ESP32 HEXAPOD READY");
    }
  }

  // Read newline-terminated TCP commands
  if (piClient && piClient.connected()) {
    while (piClient.available()) {
      char c = (char)piClient.read();

      if (c == '\n') {
        String cmd = tcpBuffer;
        tcpBuffer = "";

        cmd.trim();

        if (cmd.length() > 0) {
          lastPiMessage = millis();
          processCommand(cmd);
        }
      }
      else if (c != '\r') {
        if (tcpBuffer.length() < 100) {
          tcpBuffer += c;
        }
        else {
          tcpBuffer = "";
          Serial.println("ERROR: TCP command too long");
        }
      }
    }
  }

  // Heartbeat timeout while gait is active
  if (piClientWasConnected &&
      currentCommand != CMD_STOP &&
      millis() - lastPiMessage > PI_HEARTBEAT_TIMEOUT) {

    haltGait("Pi heartbeat timeout; gait halted.");

    sendReply("ERROR: HEARTBEAT TIMEOUT");
  }

  // Process timed arm return and cutter runtime safety.
  updateArmSequence();
  updateCutterSafety();
}

// =================================================
// RESPONSIVE DELAY
// =================================================
bool waitWithCommandCheck(unsigned long duration)
{
  unsigned long start = millis();

  while (millis() - start < duration) {
    readCommand();

    if (stopRequested) return false;

    delay(2);
  }

  return true;
}

// =================================================
// MOVE THREE SERVOS TOGETHER
// =================================================
bool move3Servos(
  uint8_t ch1, int start1, int end1,
  uint8_t ch2, int start2, int end2,
  uint8_t ch3, int start3, int end3,
  int speedDelay
)
{
  int steps1 = abs(end1 - start1);
  int steps2 = abs(end2 - start2);
  int steps3 = abs(end3 - start3);

  int maxSteps = max(steps1, max(steps2, steps3));

  if (maxSteps == 0) return true;

  for (int i = 0; i <= maxSteps; i++) {
    readCommand();

    if (stopRequested) return false;

    int a1 = start1 + ((end1 - start1) * i / maxSteps);
    int a2 = start2 + ((end2 - start2) * i / maxSteps);
    int a3 = start3 + ((end3 - start3) * i / maxSteps);

    setServo(ch1, a1);
    setServo(ch2, a2);
    setServo(ch3, a3);

    if (!waitWithCommandCheck(speedDelay)) return false;
  }

  return true;
}

// =================================================
// STAND POSITION
// =================================================
void standPosition()
{
  Serial.println("Setting all servos to 0 degrees");

  for (int i = 0; i < 12; i++) {
    setServo(i, 0);
  }
}

// =================================================
// TRIPOD A
// FEMURS: 1, 5, 9
// COXAS : 0, 4, 8
// =================================================
bool tripodA()
{
  if (!move3Servos(
    1, 0, LIFT,
    5, 0, LIFT,
    9, 0, LIFT,
    MOVE_DELAY)) return false;

  if (!waitWithCommandCheck(LIFT_DELAY)) return false;

  if (!move3Servos(
    0, 0, FORWARD,
    4, 0, FORWARD,
    8, 0, FORWARD,
    MOVE_DELAY)) return false;

  if (!waitWithCommandCheck(STEP_DELAY)) return false;

  if (!move3Servos(
    1, LIFT, 0,
    5, LIFT, 0,
    9, LIFT, 0,
    MOVE_DELAY)) return false;

  if (!waitWithCommandCheck(LIFT_DELAY)) return false;

  if (!move3Servos(
    0, FORWARD, BACKWARD,
    4, FORWARD, BACKWARD,
    8, FORWARD, BACKWARD,
    MOVE_DELAY)) return false;

  return waitWithCommandCheck(RESET_DELAY);
}

// =================================================
// TRIPOD B
// FEMURS: 3, 7, 11
// COXAS : 2, 6, 10
// =================================================
bool tripodB()
{
  if (!move3Servos(
    3, 0, LIFT,
    7, 0, LIFT,
    11, 0, LIFT,
    MOVE_DELAY)) return false;

  if (!waitWithCommandCheck(LIFT_DELAY)) return false;

  if (!move3Servos(
    2, 0, FORWARD,
    6, 0, FORWARD,
    10, 0, FORWARD,
    MOVE_DELAY)) return false;

  if (!waitWithCommandCheck(STEP_DELAY)) return false;

  if (!move3Servos(
    3, LIFT, 0,
    7, LIFT, 0,
    11, LIFT, 0,
    MOVE_DELAY)) return false;

  if (!waitWithCommandCheck(LIFT_DELAY)) return false;

  if (!move3Servos(
    2, FORWARD, BACKWARD,
    6, FORWARD, BACKWARD,
    10, FORWARD, BACKWARD,
    MOVE_DELAY)) return false;

  return waitWithCommandCheck(RESET_DELAY);
}

// =================================================
// FORWARD
// =================================================
void walkForward()
{
  if (!tripodA()) return;
  if (currentCommand != CMD_FORWARD) return;

  tripodB();
}

// =================================================
// BACKWARD
// =================================================
void walkBackward()
{
  if (!move3Servos(
    1, 0, LIFT,
    5, 0, LIFT,
    9, 0, LIFT,
    MOVE_DELAY)) return;

  if (!waitWithCommandCheck(LIFT_DELAY)) return;

  if (!move3Servos(
    0, 0, BACKWARD,
    4, 0, BACKWARD,
    8, 0, BACKWARD,
    MOVE_DELAY)) return;

  if (!waitWithCommandCheck(STEP_DELAY)) return;

  if (!move3Servos(
    1, LIFT, 0,
    5, LIFT, 0,
    9, LIFT, 0,
    MOVE_DELAY)) return;

  if (!waitWithCommandCheck(LIFT_DELAY)) return;

  if (!move3Servos(
    0, BACKWARD, FORWARD,
    4, BACKWARD, FORWARD,
    8, BACKWARD, FORWARD,
    MOVE_DELAY)) return;

  if (!waitWithCommandCheck(RESET_DELAY)) return;
  if (currentCommand != CMD_BACKWARD) return;

  if (!move3Servos(
    3, 0, LIFT,
    7, 0, LIFT,
    11, 0, LIFT,
    MOVE_DELAY)) return;

  if (!waitWithCommandCheck(LIFT_DELAY)) return;

  if (!move3Servos(
    2, 0, BACKWARD,
    6, 0, BACKWARD,
    10, 0, BACKWARD,
    MOVE_DELAY)) return;

  if (!waitWithCommandCheck(STEP_DELAY)) return;

  if (!move3Servos(
    3, LIFT, 0,
    7, LIFT, 0,
    11, LIFT, 0,
    MOVE_DELAY)) return;

  if (!waitWithCommandCheck(LIFT_DELAY)) return;

  if (!move3Servos(
    2, BACKWARD, FORWARD,
    6, BACKWARD, FORWARD,
    10, BACKWARD, FORWARD,
    MOVE_DELAY)) return;

  waitWithCommandCheck(RESET_DELAY);
}

// =================================================
// LEFT TURN
// =================================================
void turnLeft()
{
  if (!move3Servos(
    1, 0, LIFT,
    5, 0, LIFT,
    9, 0, LIFT,
    MOVE_DELAY)) return;

  if (!waitWithCommandCheck(LIFT_DELAY)) return;

  if (!move3Servos(
    0, 0, FORWARD,
    4, 0, BACKWARD,
    8, 0, FORWARD,
    MOVE_DELAY)) return;

  if (!waitWithCommandCheck(STEP_DELAY)) return;

  if (!move3Servos(
    1, LIFT, 0,
    5, LIFT, 0,
    9, LIFT, 0,
    MOVE_DELAY)) return;

  if (!waitWithCommandCheck(LIFT_DELAY)) return;
  if (currentCommand != CMD_LEFT) return;

  if (!move3Servos(
    3, 0, LIFT,
    7, 0, LIFT,
    11, 0, LIFT,
    MOVE_DELAY)) return;

  if (!waitWithCommandCheck(LIFT_DELAY)) return;

  if (!move3Servos(
    2, 0, BACKWARD,
    6, 0, FORWARD,
    10, 0, BACKWARD,
    MOVE_DELAY)) return;

  if (!waitWithCommandCheck(STEP_DELAY)) return;

  if (!move3Servos(
    3, LIFT, 0,
    7, LIFT, 0,
    11, LIFT, 0,
    MOVE_DELAY)) return;

  waitWithCommandCheck(LIFT_DELAY);
}

// =================================================
// RIGHT TURN
// =================================================
void turnRight()
{
  if (!move3Servos(
    1, 0, LIFT,
    5, 0, LIFT,
    9, 0, LIFT,
    MOVE_DELAY)) return;

  if (!waitWithCommandCheck(LIFT_DELAY)) return;

  if (!move3Servos(
    0, 0, BACKWARD,
    4, 0, FORWARD,
    8, 0, BACKWARD,
    MOVE_DELAY)) return;

  if (!waitWithCommandCheck(STEP_DELAY)) return;

  if (!move3Servos(
    1, LIFT, 0,
    5, LIFT, 0,
    9, LIFT, 0,
    MOVE_DELAY)) return;

  if (!waitWithCommandCheck(LIFT_DELAY)) return;
  if (currentCommand != CMD_RIGHT) return;

  if (!move3Servos(
    3, 0, LIFT,
    7, 0, LIFT,
    11, 0, LIFT,
    MOVE_DELAY)) return;

  if (!waitWithCommandCheck(LIFT_DELAY)) return;

  if (!move3Servos(
    2, 0, FORWARD,
    6, 0, BACKWARD,
    10, 0, FORWARD,
    MOVE_DELAY)) return;

  if (!waitWithCommandCheck(STEP_DELAY)) return;

  if (!move3Servos(
    3, LIFT, 0,
    7, LIFT, 0,
    11, LIFT, 0,
    MOVE_DELAY)) return;

  waitWithCommandCheck(LIFT_DELAY);
}

// =================================================
// SETUP
// =================================================
void setup()
{
  Serial.begin(115200);
  Serial.setTimeout(30);

  setupCutterMotor(); // TB6612FNG starts disabled

  Wire.begin(21, 22);

  pwm.begin();
  pwm.setPWMFreq(50);

  delay(500);

  Serial.println();
  Serial.println("==============================");
  Serial.println("ESP32 HEXAPOD CONTROLLER");
  Serial.println("==============================");

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);
  WiFi.setSleep(false);

  startWiFiConnection();

  Serial.println("Connecting to Wi-Fi...");
  Serial.println("Automatic Wi-Fi retry enabled.");

  Serial.println("F = FORWARD (continuous)");
  Serial.println("STEP_ONCE = one forward gait cycle");
  Serial.println("B = BACKWARD");
  Serial.println("L = LEFT");
  Serial.println("R = RIGHT");
  Serial.println("S = STOP (all servos to 0)");
  Serial.println("HALT = stop gait; hold current servo commands");
  Serial.println("PING = heartbeat test");
  Serial.println("STATUS = connection test");
  Serial.println("WEED_DETECTED / CUT_SEQUENCE = arm + cutter automatic cycle");
  Serial.println("CUT_ON = cutter on (max 2 seconds)");
  Serial.println("CUT_OFF = cutter off");
  Serial.println("==============================");

  standPosition();

  // ADDED: initialize arm at requested home angles
  setServo(ARM12_BASE_CH, ARM12_HOME_ANGLE);
  setServo(ARM13_SHOULDER_CH, ARM13_FIXED_ANGLE);

  Serial.println("ARM12 HOME = 125 degrees");
  Serial.println("ARM13 FIXED = 55 degrees");
  Serial.println("Ready.");
}

// =================================================
// MAIN LOOP
// =================================================
void loop()
{
  readCommand();

  // Keep the arm sequence running while gait is stopped
  updateArmSequence();

  // Prevent leg movement while arm is returning
  if (armReturnPending) {
    delay(2);
    return;
  }

  switch (currentCommand)
  {
    case CMD_FORWARD:
      walkForward();

      // If STEP_ONCE was requested, finish after
      // one tripod A + tripod B sequence.
      if (singleStepMode) {
        singleStepMode = false;

        if (currentCommand == CMD_FORWARD &&
            !stopRequested) {
          currentCommand = CMD_STOP;
          stopRequested = true;

          Serial.println("STEP_ONCE COMPLETE");
          sendReply("OK: STEP_ONCE COMPLETE");
        }
      }
      break;

    case CMD_BACKWARD:
      walkBackward();
      break;

    case CMD_LEFT:
      turnLeft();
      break;

    case CMD_RIGHT:
      turnRight();
      break;

    case CMD_STOP:
    default:
      delay(10);
      break;
  }
}
