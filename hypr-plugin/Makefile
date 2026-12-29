CXX := g++
CXXFLAGS := -shared -fPIC -fno-gnu-unique -O3 -std=c++23 -Wall -Wextra -Wno-unused-parameter -I../include -DWLR_USE_UNSTABLE $(shell pkg-config --cflags hyprland)
LDFLAGS := -lGLESv2 -lrt

TARGET := libglass_hypr.so
INSTALL_DIR := $(HOME)/.local/lib/libglass

all: $(TARGET)

$(TARGET): libglass_hypr.cpp glass_damage.hpp ../include/libglass.h
	$(CXX) $(CXXFLAGS) -o $@ $< $(LDFLAGS)

install: $(TARGET)
	install -Dm755 $(TARGET) $(INSTALL_DIR)/$(TARGET)

clean:
	rm -f $(TARGET)

.PHONY: all install clean
