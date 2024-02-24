CXX = clang++
# The -gdwarf-4 is needed for valgrind to work with clang++-generated executables on Ubuntu 22.04 (https://www.reddit.com/r/C_Programming/comments/wau4t5/weird_error_when_trying_to_run_valgrind_possibly/)
CXXFLAGS = -std=c++20 -Ofast -DNDEBUG -march=native -gdwarf-4 -I. -fPIC
# CXXFLAGS = -std=c++20 -O0 -march=native -ggdb3 -gdwarf-4 -I. -fPIC
LDFLAGS = -lboost_program_options -lboost_random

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

BINDIR = bin
OSPREY_LIB_OBJECTS = $(addprefix $(BINDIR)/,$(OSPREY_LIB_SOURCES:.cpp=.o))
OSPREY_OBJECTS = $(addprefix $(BINDIR)/,$(OSPREY_CPP_SOURCES:.cpp=.o))
OSPREY_BENCHMARK_EXECUTABLES = $(addprefix $(BINDIR)/,$(OSPREY_BENCHMARK_NAMES))
OSPREY_TEST_OBJECTS = $(addprefix $(BINDIR)/,$(OSPREY_TEST_SOURCES:.cpp=.o))
OSPREY_EXECUTABLES = $(addprefix $(BINDIR)/,$(OSPREY_EXECUTABLE_NAMES)) $(addprefix $(BINDIR)/,$(OSPREY_PLAYGROUND_NAMES))

.PHONY: default all test clean format

default: $(OSPREY_EXECUTABLES) $(BINDIR)/libosprey.so

all: $(OSPREY_EXECUTABLES) $(BINDIR)/libosprey.so $(BINDIR)/osprey.a $(OSPREY_BENCHMARK_EXECUTABLES) test

test: $(BINDIR)/test

$(BINDIR)/libosprey.so: $(OSPREY_LIB_OBJECTS)
	$(CXX) $+ -shared -o $(BINDIR)/libosprey.so

$(BINDIR)/osprey.a: $(OSPREY_LIB_OBJECTS)
	$(AR) rcs $(BINDIR)/osprey.a $+

$(BINDIR)/test: $(OSPREY_OBJECTS) $(OSPREY_TEST_OBJECTS)
	$(CXX) $+ $(LDFLAGS) -lboost_unit_test_framework -o $@

$(BINDIR)/%: $(OSPREY_OBJECTS) $(BINDIR)/executables/%.o
	$(CXX) $+ $(LDFLAGS) -o $@

$(BINDIR)/%: $(OSPREY_OBJECTS) $(BINDIR)/playground/%.o
	$(CXX) $+ $(LDFLAGS) -o $@

$(BINDIR)/%: $(OSPREY_OBJECTS) $(BINDIR)/benchmarks/%.o
	$(CXX) $+ $(LDFLAGS) -lbenchmark -o $@

$(BINDIR)/lib/%.o: lib/%.cpp $(OSPREY_HEADERS)
	mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BINDIR)/%.o: %.cpp $(OSPREY_HEADERS)
	mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

clean:
	rm -rf bin

format:
	clang-format -i $(OSPREY_CPP_SOURCES) $(OSPREY_HEADERS) $(OSPREY_BENCHMARK_SOURCES) $(OSPREY_EXECUTABLE_SOURCES) $(OSPREY_PLAYGROUND_SOURCES)
