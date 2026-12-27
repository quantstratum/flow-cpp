BUILD_DIR ?= build
GENERATOR ?= Ninja
LLVM_BIN ?= /opt/homebrew/opt/llvm/bin
CLANG_FORMAT ?= $(or $(shell command -v clang-format),$(LLVM_BIN)/clang-format)
CLANG_TIDY ?= $(or $(shell command -v clang-tidy),$(LLVM_BIN)/clang-tidy)

SOURCES := $(wildcard include/flow/*.hpp src/*.hpp src/*.cpp tests/*.hpp tests/*.cpp examples/*.cpp)
UNITS := $(wildcard src/*.cpp tests/*.cpp examples/*.cpp)
CONFIGURE = cmake -S . -G $(GENERATOR) -DFLOW_WARNINGS_AS_ERRORS=ON

.PHONY: fmt fmt-check configure lint build test sanitize clean pre-push

fmt:
	$(CLANG_FORMAT) -i $(SOURCES)

fmt-check:
	$(CLANG_FORMAT) --dry-run --Werror $(SOURCES)

configure:
	$(CONFIGURE) -B $(BUILD_DIR)/release -DCMAKE_BUILD_TYPE=Release

lint: configure
	$(CLANG_TIDY) --quiet -p $(BUILD_DIR)/release $(UNITS)

build: configure
	cmake --build $(BUILD_DIR)/release

test: build
	ctest --test-dir $(BUILD_DIR)/release --verbose

sanitize:
	$(CONFIGURE) -B $(BUILD_DIR)/sanitize -DCMAKE_BUILD_TYPE=Debug -DFLOW_SANITIZE=ON
	cmake --build $(BUILD_DIR)/sanitize
	ctest --test-dir $(BUILD_DIR)/sanitize --verbose

clean:
	rm -rf $(BUILD_DIR)

pre-push: fmt-check lint test sanitize
