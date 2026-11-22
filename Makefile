# Host-side targets, plus target (QNX) checks that need the SDP and a running guest
# (see qnx/build-image.sh and qnx/run-guest.sh).
CXX      ?= g++
CXXFLAGS ?= -std=c++20 -O2 -Wall -Wextra -Werror

.PHONY: params proofs trace trace-qnx test-host clean

QNX_SDP   ?= $(HOME)/qnx800
IMAGE_DIR ?= $(HOME)/qnx-img
QNX_CXX   = . $(QNX_SDP)/qnxsdp-env.sh >/dev/null && q++ -Vgcc_ntox86_64_cxx
GUEST_SCP = scp -P 2222 -i $(IMAGE_DIR)/guest_key -o IdentitiesOnly=yes -o StrictHostKeyChecking=no \
            -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR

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

build/qnx/trace_replay: tests/trace_replay.cpp supervisor/step.cpp supervisor/step.h common/params.h
	mkdir -p build/qnx
	$(QNX_CXX) $(CXXFLAGS) -o $@ tests/trace_replay.cpp supervisor/step.cpp

# Same traces, same test, built for QNX and run inside the guest. The guest's report
# must equal the host's line for line.
trace-qnx: build/trace.txt build/trace_replay build/qnx/trace_replay   ## replay inside the QNX guest
	gzip -kf -1 build/trace.txt
	$(GUEST_SCP) build/qnx/trace_replay build/trace.txt.gz root@127.0.0.1:/data/home/root/
	qnx/run-guest.sh ssh 'cd /data/home/root && gunzip -c trace.txt.gz | ./trace_replay' > build/qnx/replay.out
	./build/trace_replay < build/trace.txt > build/replay-host.out
	diff build/qnx/replay.out build/replay-host.out
	@head -1 build/qnx/replay.out; echo "guest report identical to host report"

test-host: proofs trace                     ## everything that runs without QNX
	python3 -m pytest tests -q

clean:
	rm -rf build
