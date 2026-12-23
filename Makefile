# SubPipeCLI POSIX Makefile (macOS / Linux convenience build without CMake)
UNAME_S := $(shell uname -s)
CXX ?= clang++
BUILD_DIR := build
BIN := $(BUILD_DIR)/subpipecli

# Detect OpenCV 5 or OpenCV 4 via pkg-config
OPENCV_PKG := $(shell pkg-config --exists opencv5 && echo opencv5 || (pkg-config --exists opencv4 && echo opencv4 || echo opencv))
OPENCV_CFLAGS := $(shell pkg-config --cflags $(OPENCV_PKG))
OPENCV_LIBDIR := $(shell pkg-config --variable=libdir $(OPENCV_PKG))
OPENCV_GEOM := $(if $(filter opencv5,$(OPENCV_PKG)),-lopencv_geometry,)
OPENCV_LIBS := -L$(OPENCV_LIBDIR) -lopencv_core -lopencv_imgproc -lopencv_imgcodecs $(OPENCV_GEOM)

FFMPEG_CFLAGS := $(shell pkg-config --cflags libavformat libavcodec libavutil)
FFMPEG_LIBS := $(shell pkg-config --libs libavformat libavcodec libavutil)

CURL_CFLAGS := $(shell pkg-config --cflags libcurl)
CURL_LIBS := $(shell pkg-config --libs libcurl)

JSON_CFLAGS := $(shell pkg-config --cflags nlohmann_json 2>/dev/null)

CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Isrc -Ithird_party $(OPENCV_CFLAGS) $(FFMPEG_CFLAGS) $(CURL_CFLAGS) $(JSON_CFLAGS)
OBJCXXFLAGS := $(CXXFLAGS) -fobjc-arc
LDFLAGS := $(OPENCV_LIBS) $(FFMPEG_LIBS) $(CURL_LIBS) -pthread

ifeq ($(UNAME_S),Darwin)
    LDFLAGS += -Wl,-rpath,$(OPENCV_LIBDIR) -framework Foundation -framework AVFoundation -framework CoreMedia -framework CoreVideo -framework CoreGraphics -framework Vision
    OBJCXX_SRCS := src/media/decoder_mac.mm src/ocr/vision_mac.mm
else
    LDFLAGS += -ldl
    OBJCXX_SRCS :=
endif

CORE_SRCS := \
    src/core/roi_deriver.cpp \
    src/core/pixel_kernel.cpp \
    src/core/ink_strip.cpp \
    src/core/segmenter.cpp \
    src/core/ink_track.cpp \
    src/core/ink_read.cpp \
    src/export/ass_writer.cpp

MEDIA_SRCS := src/media/decoder_ffmpeg.cpp
OCR_SRCS := \
    src/ocr/ocr_lang.cpp \
    src/ocr/ocr_factory.cpp \
    src/ocr/ppocr_loader.cpp \
    src/ocr/setup_ocr.cpp
PROOFREAD_SRCS := \
    src/proofread/env_loader.cpp \
    src/proofread/sheet_composer.cpp \
    src/proofread/multimodal_client.cpp

LIB_CPP_SRCS := $(CORE_SRCS) $(MEDIA_SRCS) $(OCR_SRCS) $(PROOFREAD_SRCS)
LIB_MM_SRCS := $(OBJCXX_SRCS)

LIB_OBJS := $(patsubst src/%.cpp,$(BUILD_DIR)/%.o,$(LIB_CPP_SRCS)) $(patsubst src/%.mm,$(BUILD_DIR)/%.o,$(LIB_MM_SRCS))
MAIN_OBJ := $(BUILD_DIR)/main.o

.PHONY: all test clean

all: $(BIN)

$(BUILD_DIR)/%.o: src/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: src/%.mm
	@mkdir -p $(dir $@)
	$(CXX) $(OBJCXXFLAGS) -c $< -o $@

$(BIN): $(MAIN_OBJ) $(LIB_OBJS)
	@mkdir -p $(dir $@)
	$(CXX) $(MAIN_OBJ) $(LIB_OBJS) $(LDFLAGS) -o $@

TEST_BINS := $(patsubst tests/%.cpp,$(BUILD_DIR)/%,$(wildcard tests/test_*.cpp))

$(BUILD_DIR)/test_%: tests/test_%.cpp $(LIB_OBJS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $< $(LIB_OBJS) $(LDFLAGS) -o $@

test: $(TEST_BINS)
	@for t in $(TEST_BINS); do echo "=== Running $$t ==="; ./$$t || exit 1; done

clean:
	rm -rf $(BUILD_DIR)
