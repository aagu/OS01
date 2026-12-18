# user/testd/app.mk — Guest-side deterministic test orchestrator (TEST-1)
APP_SOURCES := testd.c plan_parse.c
APP_CFLAGS := -I$(OS01_ROOT)/shared/include
