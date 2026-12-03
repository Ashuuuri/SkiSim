# Waist IMU prototype

A Pico 2 W with an MPU6050 joins the SkiSim server AP at static IP `192.168.4.3`.
The default I2C wiring follows the board unit: SDA GP8, SCL GP9, 400 kHz.
The onboard LED blinks fast while Wi-Fi is disconnected and slowly when the
Wi-Fi link is up; it does not indicate IMU health or task completion.
Verify the actual wiring and common ground before powering the sensor.

Build `skisim_body` using the Pico SDK, then flash the resulting UF2. Flash the
updated `skisim_server` to the server Pico. Hitting an obstacle starts a body
task and stops the skier until the IMU detects a descent of more than
`BODY_SQUAT_M` (20 cm, in `server/src/body_protocol.h`) followed by an
ascent of the same. On the body console watch
the link status, `active`, `down`, estimated height (`h`, metres) and velocity
(`v`, metres/second). Start and completion packets are retransmitted; the
server acknowledges completion, and only one task can be pending at a time.
With an external hotspot, define a distinct `SKI_BODY_IP` in `wifi_local.h`
on the same subnet, and use the same settings on both firmware builds.
Relative height and vertical velocity are estimated continuously for monitoring,
without a server task. Starting a task resets both estimates to zero; IMU error
reinitialisation also resets the estimates.

This is an experimental IMU-only estimate, not validated on hardware. The
20 cm threshold, gravity correction, velocity leak, clamps and the
6 s down-phase timeout in `src/squat.c`
are initial tuning values, not guaranteed physical distances. Bias, sensor
orientation error and initial movement can cause drift, missed actions, or
false detections, especially over long waits. There is no timeout or task
cancellation yet. A reset of the server or body while a task is active can
lose that task. Keep the sensor firmly mounted and validate with real data.

The estimator automatically learns gyro and acceleration offsets during quiet
intervals and sets vertical velocity to zero when it judges the IMU stationary.
The stillness thresholds are experimental; slow or constant-speed movement can
look stationary and can be missed or distorted. No fixed waiting period is
required before a task, but correction needs a quiet interval to take effect.


To collect raw data, set `BODY_LOG_RAW_EVERY` in `src/main.c` to 1 for each
successful sample, or 5 for every fifth sample. The CSV line is `imu,time_us,
ax,ay,az,gx,gy,gz,height,velocity`. Accelerometer units are raw counts at
16384 counts/g; gyroscope units are raw counts at 131 counts/(degree/second).
Frequent serial output can affect sample timing; monitor timing during tests.
