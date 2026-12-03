#include <assert.h>
#include <stdio.h>
// Include the game implementation to set up a deterministic collision.
#include "../src/game.c"

int main(void) {
    game_init(1); assert(game_update(0, true, 16) & GAME_EV_START);
    g.n_obj=1;
    g.obj[0]=(game_obj_t){.kind=OBJ_ROCK,.x=0,.z=float2fix15(.1f),.half_w=float2fix15(.2f)};
    g.skier_x=0;
    assert(scroll(float2fix15(.2f), true) & GAME_EV_CRASH);
    assert(g.waiting_body && g.crashes==1);
    fix15 dist=g.dist; uint32_t run_ms=g.run_ms;
    for (int i=0; i<300; ++i) game_update(0, true, 16);
    assert(g.waiting_body && g.crash_ms==1 && g.speed==0);
    assert(g.dist==dist && g.run_ms==run_ms && g.state==GS_RUN);
    game_body_completed();
    assert(!g.waiting_body && g.crash_ms==0);
    game_update(0, false, 16); assert(g.run_ms>run_ms);
    // A completed last gate cannot bypass the crash recovery.
    g.waiting_body=true; g.crash_ms=GAME_CRASH_MS; g.gates_total=SKI_RUN_GATES;
    assert(!(game_update(0,false,16)&GAME_EV_END)); assert(g.state==GS_RUN);
    game_body_completed(); assert(game_update(0,false,16)&GAME_EV_END);
    assert(g.state==GS_RESULT);
    puts("crash wait, completion and final-gate recovery passed");
}
