/* coverflow - landscape Cover Flow for iTunes (see coverflow.c). */
#ifndef ITUNES_COVERFLOW_H
#define ITUNES_COVERFLOW_H

#include <stdbool.h>

/* Once per UI frame: follows the accelerometer, runs the scene while shown. */
void cf_frame(void);
bool cf_active(void);
/* Preview/testing: 90 or 270 enters at that rotation, 0 leaves. */
void cf_force(int rot);

#endif
