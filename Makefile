ifndef PROJECT_DIR
$(error PROJECT_DIR is not set)
endif

BINDIR = bin

CLANG ?= clang
CC = $(CLANG)
CXX = $(CLANG)++
# The -gdwarf-4 is needed for valgrind to work with clang++-generated executables on Ubuntu 22.04 (https://www.reddit.com/r/C_Programming/comments/wau4t5/weird_error_when_trying_to_run_valgrind_possibly/)
CFLAGS := -g -O2 -Wall -I$(BINDIR)/include -I$(PROJECT_DIR)/linux/include/uapi -I$(PROJECT_DIR)/linux/include -I$(PROJECT_DIR)/linux/tools/include/uapi -I$(PROJECT_DIR)/linux/tools/lib
CXXFLAGS = -g -std=c++20 -Ofast -DNDEBUG -march=native -gdwarf-4 -fPIC -I. -I$(BINDIR)/include -I$(PROJECT_DIR)/linux/include/uapi -I$(PROJECT_DIR)/linux/include -I$(PROJECT_DIR)/linux/tools/include/uapi -I$(PROJECT_DIR)/linux/tools/lib
# CXXFLAGS = -std=c++20 -O0 -march=native -ggdb3 -gdwarf-4 -I. -fPIC
LDFLAGS = -lboost_program_options -lboost_random -lelf -lz

AR = ar

OSPREY_LIB_DIRS = lib memprog util
OSPREY_LIB_SOURCES = $(foreach dir,$(OSPREY_LIB_DIRS),$(wildcard $(dir)/*.cpp))

OSPREY_SRC_DIRS = lib memprog util
OSPREY_CPP_SOURCES = $(foreach dir,$(OSPREY_SRC_DIRS),$(wildcard $(dir)/*.cpp))
OSPREY_HEADERS = $(foreach dir,$(OSPREY_SRC_DIRS),$(wildcard $(dir)/*.hpp))

OSPREY_BENCHMARK_SOURCES = $(wildcard benchmarks/*.cpp)
OSPREY_BENCHMARK_NAMES = $(foreach file,$(OSPREY_BENCHMARK_SOURCES),$(notdir $(basename $(file))))
OSPREY_TEST_SOURCES = $(wildcard tests/*.cpp)
OSPREY_EXECUTABLE_SOURCES = $(wildcard executables/*.cpp)
OSPREY_EXECUTABLE_NAMES = $(foreach file,$(OSPREY_EXECUTABLE_SOURCES),$(notdir $(basename $(file))))
OSPREY_PLAYGROUND_SOURCES = $(wildcard playground/*.cpp)
OSPREY_PLAYGROUND_NAMES = $(foreach file,$(OSPREY_PLAYGROUND_SOURCES),$(notdir $(basename $(file))))

OSPREY_LIB_OBJECTS = $(addprefix $(BINDIR)/,$(OSPREY_LIB_SOURCES:.cpp=.o))
OSPREY_OBJECTS = $(addprefix $(BINDIR)/,$(OSPREY_CPP_SOURCES:.cpp=.o))
OSPREY_BENCHMARK_EXECUTABLES = $(addprefix $(BINDIR)/,$(OSPREY_BENCHMARK_NAMES))
OSPREY_TEST_OBJECTS = $(addprefix $(BINDIR)/,$(OSPREY_TEST_SOURCES:.cpp=.o))
OSPREY_EXECUTABLES = $(addprefix $(BINDIR)/,$(OSPREY_EXECUTABLE_NAMES)) $(addprefix $(BINDIR)/,$(OSPREY_PLAYGROUND_NAMES))

LIBBPF_OBJ_SHARED := $(abspath $(PROJECT_DIR)/linux/tools/lib/bpf/libbpf.so)
LIBBPF_OBJ_STATIC := $(abspath $(PROJECT_DIR)/linux/tools/lib/bpf/libbpf.a)
BPFTOOL ?= $(PROJECT_DIR)/linux/tools/bpf/bpftool/bootstrap/bpftool

CLANG_BPF_SYS_INCLUDES ?= $(shell $(CLANG) -v -E - </dev/null 2>&1 \
	| sed -n '/<...> search starts here:/,/End of search list./{ s| \(/.*\)|-idirafter \1|p }')

.PHONY: default all test clean format

default: $(OSPREY_EXECUTABLES) $(BINDIR)/libosprey.so

all: $(OSPREY_EXECUTABLES) $(BINDIR)/libosprey.so $(BINDIR)/osprey.a $(OSPREY_BENCHMARK_EXECUTABLES) test

test: $(BINDIR)/test

# Build BPF code
$(BINDIR)/pftracer.bpf.o:
	$(call msg,BPF,$@)
	mkdir -p $(dir $@)
	$(Q)$(CLANG) $(CFLAGS) -target bpf $(CLANG_BPF_SYS_INCLUDES) -c pftracer/pftracer.bpf.c -o bin/pftracer.tmp.bpf.o
	$(Q)$(BPFTOOL) gen object $@ bin/pftracer.tmp.bpf.o

# Generate BPF skeletons
$(BINDIR)/include/pftracer.skel.h: $(BINDIR)/pftracer.bpf.o $(BPFTOOL)
	$(call msg,GEN-SKEL,$@)
	mkdir -p $(dir $@)
	$(Q)$(BPFTOOL) gen skeleton $< > $@

$(BINDIR)/libosprey.so: $(OSPREY_LIB_OBJECTS) $(LIBBPF_OBJ_SHARED)
	$(CXX) $+ -shared -o $(BINDIR)/libosprey.so

$(BINDIR)/osprey.a: $(OSPREY_LIB_OBJECTS) $(LIBBPF_OBJ_STATIC)
	$(AR) rcs $(BINDIR)/osprey.a $+

$(BINDIR)/test: $(OSPREY_OBJECTS) $(OSPREY_TEST_OBJECTS)
	$(CXX) $+ $(LDFLAGS) -lboost_unit_test_framework -o $@

$(BINDIR)/%: $(OSPREY_OBJECTS) $(BINDIR)/executables/%.o $(LIBBPF_OBJ_STATIC)
	$(CXX) $+ $(LDFLAGS) -o $@

$(BINDIR)/%: $(OSPREY_OBJECTS) $(BINDIR)/playground/%.o $(LIBBPF_OBJ_STATIC)
	$(CXX) $+ $(LDFLAGS) -o $@

$(BINDIR)/%: $(OSPREY_OBJECTS) $(BINDIR)/benchmarks/%.o $(LIBBPF_OBJ_STATIC)
	$(CXX) $+ $(LDFLAGS) -lbenchmark -o $@

$(BINDIR)/lib/%.o: lib/%.cpp $(OSPREY_HEADERS) $(BINDIR)/include/pftracer.skel.h
	mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BINDIR)/%.o: %.cpp $(OSPREY_HEADERS) $(BINDIR)/include/pftracer.skel.h
	mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

clean:
	rm -rf bin

format:
	clang-format -i $(OSPREY_CPP_SOURCES) $(OSPREY_HEADERS) $(OSPREY_BENCHMARK_SOURCES) $(OSPREY_EXECUTABLE_SOURCES) $(OSPREY_PLAYGROUND_SOURCES)
