# Usermods

Features few boards want. Each one is an ESP-IDF component in its own directory here, and the core never names
it: the usermod describes itself once and the core calls it at fixed points. The API is `main/usermod.h`.

Every usermod is off on every board until it is switched on for that board, in the page's Usermods section or
with `POST /api/usermods?name=<name>&on=1`. While it is off, the board runs exactly as it would without it.

## How it fits together

- `HL_USERMOD(id) = { ... }` puts a descriptor (name, title, about, hooks) in the section `.hl_usermod_desc.<id>`.
- `main/usermods.lf` gathers those sections from every component into one table in flash, sorted by name, between
  `_hl_usermod_array_start` and `_hl_usermod_array_end`. This is how ESP-IDF registers its trace encoders
  (`components/esp_trace`), and Zephyr its iterable sections.
- `main/usermods.c` walks the table: it keeps each usermod's on/off in NVS (`um_<name>`) and calls the hooks from
  the places they are named after. `usermod.h` lists the hooks and which task runs each.

## Writing one

```
usermods/<name>/
  CMakeLists.txt
  Kconfig        config HL_USERMOD_<NAME>: say n to leave it out of the image
  <name>.c       the code and its HL_USERMOD descriptor
  <name>.js      optional: its controls on the page
```

`CMakeLists.txt` compiles the sources only when the option is on, and links the component whole: nothing calls a
usermod by name, so the linker would otherwise drop it.

```cmake
set(srcs)
set(embed)
if(CONFIG_HL_USERMOD_<NAME>)
    set(srcs "<name>.c")
    set(embed "<name>.js")
endif()
idf_component_register(SRCS ${srcs}
                       PRIV_REQUIRES main ...
                       EMBED_TXTFILES ${embed}
                       WHOLE_ARCHIVE)
```

The descriptor names only the hooks the usermod uses:

```c
extern const char name_js[] asm("_binary_<name>_js_start");

HL_USERMOD(name) = {
    .name = "name", .title = "Shown on the page", .about = "One or two sentences.",
    .init = init, .enable = enable, .splitter_tick = tick, .ui = name_js,
};
```

A usermod owns its settings in NVS and its HTTP routes, and answers 409 on them while it is off. The page loads
its script, which builds its own controls and calls `hlUsermod(name, { state(m), board(b) })`
(`main/www/index.html`).
