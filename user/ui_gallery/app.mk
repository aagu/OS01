# GUI-7C: Declarative MD3 Widget Gallery (pure libui.so + libwm.so + libgfx.so, zero libgui/libinput).
APP_SOURCES := gallery_main.c gallery_model.c gallery_ui.c
APP_LDLIBS  := -lui -lwm -lgfx
