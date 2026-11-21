# Host-side targets. Target (QNX) builds are added once the SDP is installed.
CXX      ?= g++
CXXFLAGS ?= -std=c++20 -O2 -Wall -Wextra -Werror

.PHONY: params proofs trace test-host clean

params:            ## regenerate Lean and C++ parameters from common/params.toml
	python3 common/gen_params.py

proofs:            ## build the Lean model and all proofs
	python3 common/gen_params.py --check
	cd lean && lake build

build/trace.txt: lean/TraceGen.lean lean/Steadyhand/Step.lean lean/Steadyhand/Params.lean
	mkdir -p build
	cd lean && lake exe tracegen > ../build/trace.txt

build/trace_replay: tests/trace_replay.cpp supervisor/step.cpp supervisor/step.h common/params.h
	mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ tests/trace_replay.cpp supervisor/step.cpp

trace: build/trace.txt build/trace_replay   ## replay Lean traces through the C++ twin
	./build/trace_replay < build/trace.txt

test-host: proofs trace                     ## everything that runs without QNX
	python3 -m pytest tests -q

clean:
	rm -rf build
