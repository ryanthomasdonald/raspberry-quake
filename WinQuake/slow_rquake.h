// slow_rquake.h -- where a frame's time goes (slow_rquake.c)

typedef enum
{
	SLOW_GAME,			// all that isn't one of the others
	SLOW_SEEING,		// what is in view, and what is in front
	SLOW_DRAWING,
	SLOW_2D,			// menus, status bar, console
	SLOW_SCREEN,		// to the display
	SLOW_PARTS
} slowpart_t;

void Slow_Enter (slowpart_t part);
void Slow_Frame (void);
void Slow_Write (void);
