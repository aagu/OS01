# config/dte/dte-sources.mk — source file and built-in config lists for dte v1.11.1.
# Kept in sync with thirdpart/dte/mk/build.mk.

DTE_BUILTIN_SYNTAX_FILES := \
	awk c coccinelle config css d diff docker dte gcode gitcommit \
	gitignore gitrebase go gomod html ini java javascript json lisp \
	lua mail make markdown meson nginx ninja php python robotstxt \
	roff ruby scheme sed sh sql tex texmfcnf tmux vala xml xresources \
	zig inc/c-comment inc/c-uchar

DTE_BUILTIN_CONFIGS := $(addprefix config/, \
	rc binding/default compiler/gcc compiler/go \
	$(addprefix color/, reset default darkgray) \
	$(addprefix syntax/, $(DTE_BUILTIN_SYNTAX_FILES)))

DTE_UTIL_SRCS := $(addprefix util/, \
	array.c ascii.c base64.c debug.c fd.c fork-exec.c hashmap.c hashset.c \
	intern.c intmap.c log.c numtostr.c path.c ptr-array.c readfile.c \
	string.c strtonum.c time-util.c unicode.c utf8.c xmalloc.c xmemmem.c \
	xreadwrite.c xsnprintf.c xstdio.c)

DTE_COMMAND_SRCS := $(addprefix command/, \
	alias.c args.c cache.c macro.c parse.c run.c serialize.c)

DTE_EDITORCONFIG_SRCS := $(addprefix editorconfig/, \
	editorconfig.c ini.c match.c)

DTE_SYNTAX_SRCS := $(addprefix syntax/, \
	color.c highlight.c merge.c state.c syntax.c)

DTE_TERMINAL_SRCS := $(addprefix terminal/, \
	color.c cursor.c input.c ioctl.c key.c linux.c mode.c osc52.c \
	output.c parse.c rxvt.c style.c terminal.c)

DTE_CORE_SRCS := \
	bind.c block.c block-iter.c bookmark.c buffer.c change.c cmdline.c \
	commands.c compat.c compiler.c completion.c config.c convert.c copy.c \
	ctags.c edit.c editor.c encoding.c error.c exec.c file-history.c \
	file-option.c filetype.c frame.c history.c indent.c load-save.c lock.c \
	main.c misc.c mode.c move.c msg.c options.c regexp.c replace.c \
	search.c selection.c shift.c show.c signals.c spawn.c status.c tag.c \
	vars.c view.c window.c \
	screen-cmdline.c screen-prompt.c screen-status.c screen-tabbar.c \
	screen-view.c screen-window.c screen.c

DTE_SRCS := \
	$(DTE_CORE_SRCS) \
	$(DTE_COMMAND_SRCS) \
	$(DTE_EDITORCONFIG_SRCS) \
	$(DTE_SYNTAX_SRCS) \
	$(DTE_TERMINAL_SRCS) \
	$(DTE_UTIL_SRCS)
