// assets.S - the fonts (SIL Open Font License 1.1, third_party/fonts) and
// the wallpaper, inside the desktop program
    .section .rodata
    .balign 16
    .global font_kr, font_kr_medium, font_kr_semi, font_kr_bold
font_kr: .incbin "third_party/fonts/ProximaKR-Regular.ttf"
    .balign 16
font_kr_medium: .incbin "third_party/fonts/ProximaKR-Medium.ttf"
    .balign 16
font_kr_semi: .incbin "third_party/fonts/ProximaKR-SemiBold.ttf"
    .balign 16
font_kr_bold: .incbin "third_party/fonts/ProximaKR-Bold.ttf"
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
// the lock screen clock's faces (third_party/fonts/clock: letters, digits and
// marks only; each under its own SIL Open Font License 1.1, credited in README)
font_clock: .incbin "third_party/fonts/InterDisplay-Bold.ttf"
    .balign 16
    .global face_interdisplay_medium
face_interdisplay_medium: .incbin "third_party/fonts/clock/InterDisplay-Medium.ttf"
    .balign 16
    .global face_interdisplay_light
face_interdisplay_light: .incbin "third_party/fonts/clock/InterDisplay-Light.ttf"
    .balign 16
    .global face_interdisplay_black
face_interdisplay_black: .incbin "third_party/fonts/clock/InterDisplay-Black.ttf"
    .balign 16
    .global face_robotoflex_tallbold
face_robotoflex_tallbold: .incbin "third_party/fonts/clock/RobotoFlex-TallBold.ttf"
    .balign 16
    .global face_robotoflex_narrow
face_robotoflex_narrow: .incbin "third_party/fonts/clock/RobotoFlex-Narrow.ttf"
    .balign 16
    .global face_robotoflex_talllight
face_robotoflex_talllight: .incbin "third_party/fonts/clock/RobotoFlex-TallLight.ttf"
    .balign 16
    .global face_oswald_semibold
face_oswald_semibold: .incbin "third_party/fonts/clock/Oswald-SemiBold.ttf"
    .balign 16
    .global face_outfit_semibold
face_outfit_semibold: .incbin "third_party/fonts/clock/Outfit-SemiBold.ttf"
    .balign 16
    .global face_proximadidone_bold
face_proximadidone_bold: .incbin "third_party/fonts/clock/ProximaDidone-Bold.ttf"
    .balign 16
    .global face_instrumentserif_regular
face_instrumentserif_regular: .incbin "third_party/fonts/clock/InstrumentSerif-Regular.ttf"
    .balign 16
    .global face_gloock_regular
face_gloock_regular: .incbin "third_party/fonts/clock/Gloock-Regular.ttf"
    .balign 16
    .global face_bigshoulders_bold
face_bigshoulders_bold: .incbin "third_party/fonts/clock/BigShoulders-Bold.ttf"
    .balign 16
    .global face_unbounded_medium
face_unbounded_medium: .incbin "third_party/fonts/clock/Unbounded-Medium.ttf"
    .balign 16
    .global face_syne_bold
face_syne_bold: .incbin "third_party/fonts/clock/Syne-Bold.ttf"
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
