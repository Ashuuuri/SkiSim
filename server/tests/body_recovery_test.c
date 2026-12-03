#include <assert.h>
#include <stdio.h>
#include "squat.h"
#include "body_protocol.h"
#define T BODY_SQUAT_M

static int sample(squat_t *s, float acceleration, int n) {
    mpu6050_raw_t r = {.az=(int16_t)(16384.0f * (1.0f + acceleration / 9.80665f))};
    int completed = 0;
    for (int i=0; i<n; ++i) completed += squat_update(s, &r, .01f);
    return completed;
}

int main(void) {
    squat_t s; squat_init(&s); sample(&s, 0, 100); squat_start(&s);
    // About 12 cm down and back up is not enough.
    assert(!sample(&s, -0.5f, 50)); assert(!sample(&s, 0.5f, 50));
    assert(!s.down); assert(!sample(&s, 0.5f, 50)); assert(!sample(&s, -0.5f, 50));
    assert(s.active);

    // Check the exact threshold: both directions must exceed BODY_SQUAT_M.
    squat_start(&s); s.gravity[0]=0; s.gravity[1]=0; s.gravity[2]=1;
    s.have_gravity=true; s.still_seconds=1; s.still=true;
    s.height=-T; s.velocity=0;
    assert(!sample(&s, 0, 1)); assert(!s.down);
    s.height=-T-0.001f;
    assert(!sample(&s, 0, 1)); assert(s.down);
    s.height=s.low+T;
    assert(!sample(&s, 0, 1)); assert(s.active);
    s.height=s.low+T+0.001f;
    assert(sample(&s, 0, 1)==1); assert(!s.active);
    assert(!sample(&s, 0, 10));

    // The motion estimator can detect a synthetic down/up of about 50 cm.
    squat_init(&s); sample(&s, 0, 100); squat_start(&s);
    assert(!sample(&s, -2, 50)); assert(!sample(&s, 2, 50));
    assert(s.down); int completed=sample(&s, 2, 50)+sample(&s, -2, 50);
    assert(completed==1 && !s.active);
    // A constant acceleration error (sensor bias) must not run away: the
    // estimate once drifted to -240 m and the task could never complete.
    squat_init(&s); sample(&s, 0, 100); squat_start(&s);
    sample(&s, -0.3f, 3000);                      // 30 s of a small bias
    assert(s.height > -1.6f && s.height < 1.6f);
    assert(s.velocity > -2.6f && s.velocity < 2.6f);

    // "Down" without coming back up times out and starts the squat over.
    squat_init(&s); sample(&s, 0, 100); squat_start(&s);
    s.gravity[0]=0; s.gravity[1]=0; s.gravity[2]=1; s.have_gravity=true;
    s.still_seconds=1; s.still=true;
    s.height=-T-0.01f; assert(!sample(&s, 0, 1)); assert(s.down);
    assert(!sample(&s, 0, 700)); assert(!s.down && s.active);
    puts("body recovery threshold and synthetic motion passed");
}
