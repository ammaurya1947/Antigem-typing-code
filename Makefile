CXX ?= g++
CXXFLAGS ?= -std=c++17 -Wall -O2 -MMD -MP $(shell pkg-config --cflags sdl3 sdl3-ttf freetype2 harfbuzz libcurl)
LDFLAGS ?= $(shell pkg-config --libs sdl3 sdl3-ttf freetype2 harfbuzz libcurl) -lz -pthread

INCLUDES := -Icommon -Ityping_engines -Ilearn_typing -Ionline_test -Igame_arcade

SRCS := typing_maestro_hud.cpp \
	typing_engines/instant_sprint.cpp typing_engines/custom_typing_config.cpp typing_engines/notebook_session.cpp \
	typing_engines/tts_raw.cpp typing_engines/tts_custom.cpp typing_engines/typing_test_session.cpp \
	typing_engines/typing_test_gfx.cpp typing_engines/typing_test_config.cpp typing_engines/select_paragraph.cpp \
	typing_engines/paragraph_bank.cpp typing_engines/exam_config.cpp typing_engines/exam_logos.cpp typing_engines/exam_typing.cpp \
	learn_typing/learn_typing.cpp learn_typing/learn_words_db.cpp learn_typing/learn_fonts.cpp \
	online_test/firebase_client.cpp online_test/online_test_common.cpp online_test/create_room.cpp online_test/online_test_hub.cpp \
	game_arcade/typing_arcade.cpp game_arcade/typing_space.cpp game_arcade/bubble_typer.cpp game_arcade/type_or_die.cpp \
	game_arcade/word_database.cpp game_arcade/typing_race.cpp \
	common/typing_backend.cpp common/review_page.cpp common/test_history_page.cpp common/profile_page.cpp \
	common/keymap_heatmap.cpp common/hindi_keymap.cpp common/ar_typing_bank.cpp \
	common/english_words.cpp common/hindi_words.cpp
TMPBASE := $(if $(TMPDIR),$(TMPDIR),$(PREFIX)/tmp)
OBJDIR := $(TMPBASE)/tm_hud_obj
OBJS := $(patsubst %.cpp,$(OBJDIR)/%.o,$(SRCS))
DEPS := $(OBJS:.o=.d)
BIN := $(TMPBASE)/typing_maestro_hud

.PHONY: all run shot clean

all: $(BIN)

$(BIN): $(OBJS)
	@mkdir -p "$(dir $(BIN))"
	$(CXX) $(OBJS) -o "$(BIN)" $(LDFLAGS)

$(OBJDIR)/%.o: %.cpp
	@mkdir -p "$(dir $@)"
	$(CXX) $(CXXFLAGS) $(INCLUDES) -c "$<" -o "$@"

-include $(DEPS)

run: $(BIN)
	DISPLAY=$${DISPLAY:-:0} "$(BIN)" --fit

shot: $(BIN)
	SDL_VIDEO_DRIVER=offscreen SDL_RENDER_DRIVER=software "$(BIN)" --shot screenshots/hud_preview.bmp

clean:
	rm -rf "$(OBJDIR)" "$(BIN)" screenshots/hud_preview.bmp
