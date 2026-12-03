#include <assert.h>
#include <stdio.h>
#include "squat.h"

static int sample(squat_t *s, float acceleration, int n) {
    mpu6050_raw_t r = {.az=(int16_t)(16384.0f * (1.0f + acceleration / 9.80665f))};
    int completed = 0;
    for (int i=0; i<n; ++i) completed += squat_update(s, &r, .01f);
    return completed;
}

int main(void) {
    squat_t s; squat_init(&s); sample(&s, 0, 100); squat_start(&s);
    // 25 cm down and back up is not enough.
    assert(!sample(&s, -1, 50)); assert(!sample(&s, 1, 50));
    assert(!s.down); assert(!sample(&s, 1, 50)); assert(!sample(&s, -1, 50));
    assert(s.active);

    // Check the exact threshold: both directions must exceed 40 cm.
    squat_start(&s); s.gravity[0]=0; s.gravity[1]=0; s.gravity[2]=1;
    s.have_gravity=true; s.still_seconds=1; s.still=true;
    s.height=-0.40f; s.velocity=0;
    assert(!sample(&s, 0, 1)); assert(!s.down);
    s.height=-0.401f;
    assert(!sample(&s, 0, 1)); assert(s.down);
    s.height=s.low+0.40f;
    assert(!sample(&s, 0, 1)); assert(s.active);
    s.height=s.low+0.401f;
    assert(sample(&s, 0, 1)==1); assert(!s.active);
    assert(!sample(&s, 0, 10));

    // The motion estimator can detect a synthetic down/up of about 50 cm.
    squat_init(&s); sample(&s, 0, 100); squat_start(&s);
    assert(!sample(&s, -2, 50)); assert(!sample(&s, 2, 50));
    assert(s.down); int completed=sample(&s, 2, 50)+sample(&s, -2, 50);
    assert(completed==1 && !s.active);
    puts("body recovery threshold and synthetic motion passed");
}
