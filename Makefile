# GNU Make + GCC (MinGW-w64 / MSYS2 on Windows, or gcc on Linux)
CC := gcc
CFLAGS := -std=c11 -Wall -Wextra -O2 -Ivendor

ifeq ($(OS),Windows_NT)
  TARGET := build/cub.exe
  WIN_GL := -lopengl32 -lgdi32
else
  TARGET := build/cub
  WIN_GL :=
endif

# GLFW: prefer pkg-config (e.g. pacman -S mingw-w64-x86_64-glfw)
ifneq ($(shell pkg-config --exists glfw3 2>/dev/null && echo 1),)
  GLFW_CFLAGS := $(shell pkg-config --cflags glfw3)
  GLFW_LIBS := $(shell pkg-config --libs glfw3)
else
  GLFW_CFLAGS :=
  GLFW_LIBS := -lglfw3
endif

LIBS := $(GLFW_LIBS) $(WIN_GL)

# --- Arabic shaping (libraqm + HarfBuzz + FriBidi + FreeType): required for connected Arabic ---
# Without this, Arabic shows isolated letters (not joined).
SHAPER := 0
RAQM_PC :=
RAQM_CFLAGS :=
RAQM_LIBS :=

ifeq ($(shell pkg-config --exists libraqm 2>/dev/null && echo 1),1)
  SHAPER := 1
  RAQM_PC := libraqm
else ifeq ($(shell pkg-config --exists raqm 2>/dev/null && echo 1),1)
  SHAPER := 1
  RAQM_PC := raqm
endif

# Windows: gcc from PATH often lacks pkg-config; use MSYS2 .pc files if present
ifeq ($(SHAPER),0)
ifeq ($(OS),Windows_NT)
  ifneq ($(wildcard C:/msys64/ucrt64/lib/pkgconfig/libraqm.pc),)
    SHAPER := 1
    RAQM_PC := libraqm
    PKG_CONFIG_PATH_FIX := C:/msys64/ucrt64/lib/pkgconfig
  else ifneq ($(wildcard C:/msys64/mingw64/lib/pkgconfig/libraqm.pc),)
    SHAPER := 1
    RAQM_PC := libraqm
    PKG_CONFIG_PATH_FIX := C:/msys64/mingw64/lib/pkgconfig
  else ifneq ($(wildcard C:/msys64/clang64/lib/pkgconfig/libraqm.pc),)
    SHAPER := 1
    RAQM_PC := libraqm
    PKG_CONFIG_PATH_FIX := C:/msys64/clang64/lib/pkgconfig
  endif
endif
endif

ifeq ($(SHAPER),1)
  ifneq ($(PKG_CONFIG_PATH_FIX),)
    RAQM_CFLAGS := $(shell PKG_CONFIG_PATH="$(PKG_CONFIG_PATH_FIX)" pkg-config --cflags $(RAQM_PC) freetype2 harfbuzz fribidi)
    RAQM_LIBS := $(shell PKG_CONFIG_PATH="$(PKG_CONFIG_PATH_FIX)" pkg-config --libs $(RAQM_PC) freetype2 harfbuzz fribidi)
  else
    RAQM_CFLAGS := $(shell pkg-config --cflags $(RAQM_PC) freetype2 harfbuzz fribidi)
    RAQM_LIBS := $(shell pkg-config --libs $(RAQM_PC) freetype2 harfbuzz fribidi)
  endif
  CFLAGS += -DCUB_SHAPER=1 $(RAQM_CFLAGS)
  LIBS += $(RAQM_LIBS)
endif

ifneq ($(OS),Windows_NT)
LIBS += -lm
endif

SRCS := main.c editor.c text_gl.c terminal.c vendor/glad/glad.c
OBJS := $(SRCS:.c=.o)

.PHONY: all clean run

all: $(TARGET)

build:
	@mkdir -p build

$(TARGET): $(OBJS) | build
	$(CC) -o $@ $(OBJS) $(LIBS)

main.o: main.c editor.h text_gl.h
	$(CC) $(CFLAGS) $(GLFW_CFLAGS) -c -o $@ $<

editor.o: editor.c editor.h
	$(CC) $(CFLAGS) $(GLFW_CFLAGS) -c -o $@ $<

text_gl.o: text_gl.c text_gl.h
	$(CC) $(CFLAGS) $(GLFW_CFLAGS) -c -o $@ $<

terminal.o: terminal.c terminal.h
	$(CC) $(CFLAGS) $(GLFW_CFLAGS) -c -o $@ $<

vendor/glad/glad.o: vendor/glad/glad.c
	$(CC) $(CFLAGS) $(GLFW_CFLAGS) -c -o $@ $<

ifeq ($(OS),Windows_NT)
clean:
	powershell.exe -NoProfile -Command "Remove-Item -Force -ErrorAction SilentlyContinue -Path 'main.o','editor.o','text_gl.o','terminal.o','vendor/glad/glad.o','build/cub.exe'"
else
clean:
	rm -f main.o editor.o text_gl.o terminal.o vendor/glad/glad.o $(TARGET)
endif

run: all
	./$(TARGET)
