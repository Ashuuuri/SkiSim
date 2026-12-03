// Experimental short-term inertial displacement estimate; tune with recordings.
#include "squat.h"
#include <math.h>
#include <string.h>
#define G 9.80665f
#define RAD_PER_DEG 0.01745329252f
// One recovery requires more than 40 cm down, then more than 40 cm up.
#define DOWN_METRES 0.40f
#define UP_METRES 0.40f
// Damping limits drift but also reduces the estimated displacement.
#define VELOCITY_DAMPING_PER_SECOND 0.98f
#define GRAVITY_CORRECTION_PER_SECOND 0.35f
// Initial tuning values: a quiet sensor near 1g for 0.5s is treated as still.
// Slow, constant-speed motion can look still to an IMU; verify on hardware.
#define STILL_GYRO_RAD_S (5.0f * RAD_PER_DEG)
#define STILL_ACCEL_TOLERANCE_G 0.03f
#define STILL_SECONDS 0.5f
#define BIAS_TIME_CONSTANT_S 1.0f
void squat_init(squat_t *s) { memset(s, 0, sizeof *s); }
void squat_start(squat_t *s) {
    // Start a new task with zero relative height and velocity.
    s->velocity = s->height = s->peak = s->low = 0;
    s->down = false;
    s->active = true;
}
bool squat_update(squat_t *s, const mpu6050_raw_t *r, float dt) {
    // 1. Convert the raw IMU readings to g and radians per second.
    float a[3] = {r->ax / 16384.0f, r->ay / 16384.0f, r->az / 16384.0f};
    float w[3] = {r->gx / 131.0f * RAD_PER_DEG,
                  r->gy / 131.0f * RAD_PER_DEG,
                  r->gz / 131.0f * RAD_PER_DEG};
    float mag = sqrtf(a[0]*a[0] + a[1]*a[1] + a[2]*a[2]);
    if (mag < 0.1f || dt <= 0 || dt > 0.05f) return false;

    // Learn the sensor's zero offsets only after a quiet interval. This does
    // not require the user to stand still before starting a task.
    float gyro_norm = sqrtf(w[0]*w[0] + w[1]*w[1] + w[2]*w[2]);
    if (fabsf(mag - 1.0f) < STILL_ACCEL_TOLERANCE_G && gyro_norm < STILL_GYRO_RAD_S)
        s->still_seconds += dt;
    else
        s->still_seconds = 0.0f;
    s->still = s->still_seconds >= STILL_SECONDS;
    if (s->still) {
        float alpha = 1.0f - expf(-dt / BIAS_TIME_CONSTANT_S);
        for (int i=0; i<3; ++i) s->gyro_bias[i] += alpha * (w[i] - s->gyro_bias[i]);
        // At rest the measured acceleration magnitude should be 1g.
        s->accel_bias += alpha * ((mag - 1.0f) - s->accel_bias);
    }
    for (int i=0; i<3; ++i) w[i] -= s->gyro_bias[i];

    // 2. Estimate the upward direction in the IMU's own coordinates.
    // Start from the accelerometer direction on the first usable sample.
    if (!s->have_gravity) {
        for (int i=0; i<3; ++i) s->gravity[i] = a[i]/mag;
        s->have_gravity = true;
    }
    // Track rotation using the gyro: a fixed world direction appears to
    // rotate in the opposite direction in the sensor's coordinates.
    float *g = s->gravity;
    float cross[3] = {w[1]*g[2]-w[2]*g[1], w[2]*g[0]-w[0]*g[2], w[0]*g[1]-w[1]*g[0]};
    for (int i=0; i<3; ++i) g[i] -= cross[i]*dt;
    // When the acceleration magnitude is near 1g, use its direction to
    // gently correct the estimate. Movement can still affect this correction.
    if (mag > 0.9f && mag < 1.1f)
        for (int i=0; i<3; ++i) g[i] += GRAVITY_CORRECTION_PER_SECOND*dt*(a[i]/mag-g[i]);
    float norm = sqrtf(g[0]*g[0]+g[1]*g[1]+g[2]*g[2]);
    if (norm < 0.01f) { s->have_gravity = false; return false; }
    for (int i=0; i<3; ++i) g[i] /= norm;

    // 3. Project the three acceleration axes onto the estimated upward
    // direction, subtract 1g, and convert to metres per second squared.
    float vertical = (a[0]*g[0]+a[1]*g[1]+a[2]*g[2]-1.0f-s->accel_bias)*G;

    // 4. Integrate acceleration into velocity, then relative height.
    // Damping helps limit drift, but also changes the estimated distance.
    float old_v = s->velocity;
    if (s->still) {
        // A stationary sensor has zero velocity; freeze height during rest.
        s->velocity = 0.0f;
    } else {
        s->velocity = (old_v + vertical*dt)*powf(VELOCITY_DAMPING_PER_SECOND, dt);
        s->height += (old_v+s->velocity)*0.5f*dt;
    }

    // Always estimate height for monitoring; only detect squats during a task.
    if (!s->active) return false;

    // 5. First find a downward movement from the highest point. Then find
    // an upward movement from the lowest point; report completion only once.
    if (!s->down) {
        if (s->height > s->peak) s->peak = s->height;
        if (s->peak-s->height > DOWN_METRES) { s->down = true; s->low = s->height; }
    } else {
        if (s->height < s->low) s->low = s->height;
        if (s->height-s->low > UP_METRES) { s->active = false; return true; }
    }
    return false;
}
