// assets.S - the fonts (SIL Open Font License 1.1, third_party/fonts) and
// the wallpaper, inside the desktop program
    .section .rodata
    .balign 16
    .global font_reg, font_med, font_semi, font_bold, font_disp, font_mono, font_clock, wall_jpg, wall_jpg_len
font_reg:  .incbin "third_party/fonts/Inter-Regular.ttf"
    .balign 16
font_med:  .incbin "third_party/fonts/Inter-Medium.ttf"
    .balign 16
font_semi: .incbin "third_party/fonts/Inter-SemiBold.ttf"
    .balign 16
font_bold: .incbin "third_party/fonts/Inter-Bold.ttf"
    .balign 16
font_disp: .incbin "third_party/fonts/InterDisplay-SemiBold.ttf"
    .balign 16
font_mono: .incbin "third_party/fonts/JetBrainsMono-Regular.ttf"
    .balign 16
font_clock: .incbin "third_party/fonts/InterDisplay-Bold.ttf"
    .balign 16
// The design's wallpaper, when user/desk/wallpaper.jpg is there (it is not
// in the repository); without it the desktop draws the design's gradient
wall_jpg:
#ifdef HAVE_WALL
    .incbin "user/desk/wallpaper.jpg"
#endif
wall_jpg_end:
    .balign 4
wall_jpg_len: .long wall_jpg_end - wall_jpg
    .section .note.GNU-stack,"",@progbits
