// lock.h - the lock screen's picture and glass clock (lock.c)
#ifndef LOCK_H
#define LOCK_H
#include "desk.h"
typedef struct {
    plutovg_surface_t* surf;   // premultiplied: the glass digits and their shadow
    int x, y, w, h;            // where it was made for (the glass shows what is there)
    int digits_top, digits_h;  // the digits inside the tile
    float cover;               // how much of it the subject hides (0..1)
} lock_clock_t;
extern int lock_has_depth;
typedef struct {
    const char* name;
    const unsigned char* ttf;
    float size, track, lift_t, lift_b, date;
} lock_face_t;
extern const lock_face_t LOCK_FACES[];
extern const int LOCK_NFACES;
const lock_face_t* lock_face(void);   // P.lockface's, and F_CLOCK set to it
void lock_wall_build(void);
float lock_crop(plutovg_surface_t* pic); // fraction of vertical overflow to crop above the screen
lock_clock_t lock_clock_make(const char* s, float size, float sy, float cx, float top);
void lock_clock_free(lock_clock_t* c);
void lock_clock_draw(const lock_clock_t* c, float cdx, float cdy, float cscale, float calpha);
// the blurred wallpaper over what is drawn, at k (the password's backdrop)
void lock_veil(float k, float dim);
// the picture moved by bg, and the clock (moved by cd, scaled about its top
// center) behind the picture's subject while it is at its full size
void lock_scene(float bgx, float bgy, const lock_clock_t* c, float cdx, float cdy, float cscale, float calpha);
#endif
