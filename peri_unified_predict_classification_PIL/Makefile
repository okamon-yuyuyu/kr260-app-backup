
CXX ?= g++
PYTHON ?= python3

TORCH_ROOT := $(shell $(PYTHON) -c "import pathlib, torch; print(pathlib.Path(torch.__file__).resolve().parent)" 2>/dev/null)
TORCH_ABI := $(shell $(PYTHON) -c "import torch; print(int(torch._C._GLIBCXX_USE_CXX11_ABI))" 2>/dev/null)
TORCH_INCLUDES := -I$(TORCH_ROOT)/include -I$(TORCH_ROOT)/include/torch/csrc/api/include
TORCH_LIBS := -L$(TORCH_ROOT)/lib -Wl,-rpath,$(TORCH_ROOT)/lib -ltorch -ltorch_cpu -lc10
OPENCV_CFLAGS := $(shell pkg-config --cflags opencv4)
OPENCV_LIBS := $(shell pkg-config --libs opencv4)

CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -Wpedantic -pthread \
	-D_GLIBCXX_USE_CXX11_ABI=$(TORCH_ABI) \
	-I. $(TORCH_INCLUDES) $(OPENCV_CFLAGS)
LDLIBS := $(OPENCV_LIBS) $(TORCH_LIBS) -pthread

TARGET := peri_unified_predict_classification_torchscript
APP_SRCS := main.cpp command.cpp camera.cpp aruco_detector.cpp encoder.cpp \
	wire_adjuster.cpp safety_logger.cpp emergency_monitor.cpp \
	torchscript_classifier.cpp prediction_logger.cpp
APP_OBJS := $(APP_SRCS:.cpp=.o)

.PHONY: all clean check-env preview
all: $(TARGET)

check-env:
	@test -n "$(TORCH_ROOT)" || (echo "Python package torch was not found" && false)
	@test -n "$(TORCH_ABI)" || (echo "Could not read PyTorch C++ ABI setting" && false)
	@pkg-config --exists opencv4 || (echo "opencv4 development package was not found" && false)
	@test -f protocol.hpp || (echo "protocol.hpp is missing from this package" && false)
	@echo "PyTorch root: $(TORCH_ROOT)"
	@echo "PyTorch C++ ABI: $(TORCH_ABI)"

$(TARGET): $(APP_OBJS) | check-env
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDLIBS)

$(APP_OBJS): | check-env

%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c $< -o $@

preview: $(TARGET)
	./$(TARGET) --preview --model models/P1_expert_classification.pt --config models/P1_expert_classification.yaml --experiment preview --max-steps 30

clean:
	rm -f $(TARGET) $(APP_OBJS)

