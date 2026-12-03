#ifndef SKISIM_BODY_LINK_H
#define SKISIM_BODY_LINK_H
#include <stdbool.h>
#include <stdint.h>
bool body_link_init(void);
// Starts a new task only when the previous task has finished.
bool body_link_start(void);
void body_link_poll(void);
bool body_link_take_completed(uint32_t *task_id);
#endif
