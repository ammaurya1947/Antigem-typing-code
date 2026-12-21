# Typing Maestro HUD

Build and run with `./run.sh` (or `make`). The main entry point is `typing_maestro_hud.cpp` in the project root.

## Project layout

- `typing_engines/` — all typing engines and their setup UI/data:
  - `tts_raw.cpp` (Raw / row engine), `tts_custom.cpp` (Custom engine), `notebook_session.cpp` (Notebook engine), `custom_typing_config.cpp` (Custom test setup)
  - `instant_sprint.cpp/.hpp` (Instant Sprint engine)
  - `exam_typing.cpp/.hpp`, `exam_config.cpp/.hpp`, `exam_logos.cpp/.hpp` (Exam engine + setup + logos)
  - `typing_test_gfx.*`, `typing_test_config.cpp`, `typing_test_setup.hpp`, `typing_test_session.*`, `select_paragraph.cpp`, `paragraph_bank.*`
  - `paragraphs/` (paragraph datasets), `assets/exam_typing_sound.wav`
- `learn_typing/` — Learn Typing screen, word database loader, `learn_typing_words.json`, bundled font provider (`learn_fonts.*`)
- `online_test/` — Online Test hub, Anywhere/Lab modes, `online_test_common.*`, Firebase client, `firebase/` rules/functions, `assets/typing_maestro_logo.bmp`
- `game_arcade/` — Typing Arcade hub, Bubble Typer, Typing Space, Type or Die, Typing Race, shared game word database/difficulty
- `common/` — shared subsystems: typing backend, review/history/profile pages, keymap heatmap, Hindi keymap, TTS utils, English/Hindi word banks
- `screenshots/` — preview screenshots and `hud_preview.bmp`
