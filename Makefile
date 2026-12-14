# Host-side targets, plus target (QNX) checks that need the SDP and a running guest
# (see qnx/build-image.sh and qnx/run-guest.sh).
SHELL    := /bin/bash
CXX      ?= g++
CXXFLAGS ?= -std=c++20 -O2 -Wall -Wextra -Werror

.PHONY: params proofs trace coverage run-control receipts event-ring plant telemetry emg-replay classifier launcher status-lines model model-parity model-parity-qnx trace-qnx qnx scenarios test-host clean check check-host dashboard-check status guest-up guest-down run replay measure measure-load measure-events measure-ladder starve-emg starve-trace

QNX_SDP   ?= $(HOME)/qnx800
IMAGE_DIR ?= $(HOME)/qnx-img
# gnu++20, not c++20: strict mode hides the POSIX and QNX declarations.
# -Wno-array-bounds -Wno-stringop-overflow: GCC 12 reports false positives inside
# libc++'s std::string concatenation at -O2; both are off for target builds only.
QNX_CXXFLAGS ?= -std=gnu++20 -O2 -Wall -Wextra -Werror -Wno-array-bounds -Wno-stringop-overflow
QNX_CXX   = . $(QNX_SDP)/qnxsdp-env.sh >/dev/null && q++ -Vgcc_ntox86_64_cxx
GUEST_SCP = scp -P 2222 -i $(IMAGE_DIR)/guest_key -o IdentitiesOnly=yes -o StrictHostKeyChecking=no \
            -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR

params:            ## regenerate Lean and C++ parameters from common/params.toml
	python3 common/gen_params.py

proofs:            ## build the Lean model and all proofs; fail on sorry or a foreign axiom
	python3 common/gen_params.py --check
	python3 tests/check_proofs.py

build/trace.txt: lean/TraceGen.lean lean/Steadyhand/Step.lean lean/Steadyhand/Params.lean
	mkdir -p build
	cd lean && lake exe tracegen > ../build/trace.txt

build/trace_replay: tests/trace_replay.cpp supervisor/step.cpp supervisor/step.h common/params.h
	mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ tests/trace_replay.cpp supervisor/step.cpp

build/run_control_test: tests/run_control_test.cpp supervisor/run_control.cpp supervisor/run_control.h \
                        supervisor/receipts.cpp supervisor/receipts.h supervisor/step.h common/messages.h common/params.h
	mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ tests/run_control_test.cpp supervisor/run_control.cpp supervisor/receipts.cpp

run-control: build/run_control_test         ## host tests for the supervisor's run control
	./build/run_control_test

build/receipts_test: tests/receipts_test.cpp supervisor/receipts.cpp supervisor/receipts.h common/params.h
	mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ tests/receipts_test.cpp supervisor/receipts.cpp

receipts: build/receipts_test               ## host tests for the supervisor's receipt registry
	./build/receipts_test

build/event_ring_test: tests/event_ring_test.cpp supervisor/event_ring.cpp supervisor/event_ring.h common/messages.h
	mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ tests/event_ring_test.cpp supervisor/event_ring.cpp

event-ring: build/event_ring_test           ## host tests for the supervisor's event ring
	./build/event_ring_test

build/plant_test: tests/plant_test.cpp hand-sim/plant.cpp hand-sim/plant.h common/messages.h common/params.h
	mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ tests/plant_test.cpp hand-sim/plant.cpp

plant: build/plant_test                     ## host tests for the simulated hand
	./build/plant_test

build/telemetry_test: tests/telemetry_test.cpp hand-sim/telemetry.cpp hand-sim/telemetry.h common/messages.h common/sched.h
	mkdir -p build
	$(CXX) $(CXXFLAGS) -pthread -o $@ tests/telemetry_test.cpp hand-sim/telemetry.cpp

telemetry: build/telemetry_test             ## host tests for hand-sim's telemetry line and hand-over
	./build/telemetry_test

build/emg_replay_test: tests/emg_replay_test.cpp emg-resmgr/replay.cpp emg-resmgr/replay.h common/emg_stream.h
	mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ tests/emg_replay_test.cpp emg-resmgr/replay.cpp

emg-replay: build/emg_replay_test           ## host tests for the replay behind /dev/emg
	./build/emg_replay_test

build/classifier_test: tests/classifier_test.cpp classifier/window.cpp classifier/window.h classifier/hold.h \
                       common/model.h common/emg_stream.h
	mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ tests/classifier_test.cpp classifier/window.cpp

classifier: build/classifier_test           ## host tests for the classifier's window
	./build/classifier_test

build/launcher_test: tests/launcher_test.cpp launcher/lifecycle.cpp launcher/lifecycle.h launcher/control.h common/messages.h common/sched.h
	mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ tests/launcher_test.cpp launcher/lifecycle.cpp

launcher: build/launcher_test               ## host tests for the launcher's policy
	./build/launcher_test

build/status_lines_test: tests/status_lines_test.cpp launcher/status_lines.cpp launcher/status_lines.h \
                         common/messages.h common/params.h
	mkdir -p build
	$(CXX) $(CXXFLAGS) -pthread -o $@ tests/status_lines_test.cpp launcher/status_lines.cpp

status-lines: build/status_lines_test       ## host tests for the launcher's status and event lines
	./build/status_lines_test

# The classifier's model. `make model` needs the arrays of a training run
# (modal run ml/modal_train.py::export, asked every time); the header is committed.
MODEL_WEIGHTS ?= build/ml/model_p18.npz
model:             ## regenerate common/model.h from the arrays of a training run
	python3 ml/export_model.py --weights $(MODEL_WEIGHTS)

build/model_parity_test: tests/model_parity_test.cpp classifier/features.h classifier/model_eval.h \
                         common/model.h common/emg_stream.h emg-resmgr/replay.cpp emg-resmgr/replay.h
	mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ tests/model_parity_test.cpp emg-resmgr/replay.cpp

model-parity: build/model_parity_test       ## model header check and host tests for features and model
	python3 ml/export_model.py --check
	./build/model_parity_test

build/qnx/model_parity_test: tests/model_parity_test.cpp classifier/features.h classifier/model_eval.h \
                             common/model.h common/emg_stream.h emg-resmgr/replay.cpp emg-resmgr/replay.h
	mkdir -p build/qnx
	$(QNX_CXX) $(QNX_CXXFLAGS) -o $@ tests/model_parity_test.cpp emg-resmgr/replay.cpp

# The same binary built for QNX and run inside the guest; its windows, features, scores and
# classes are checked against the Python reference (tests/check_model_parity.py).
model-parity-qnx: build/model_parity_test build/qnx/model_parity_test   ## features and model inside the QNX guest
	qnx/run-model-parity.sh

trace: build/trace.txt build/trace_replay   ## replay Lean traces through the C++ twin
	./build/trace_replay < build/trace.txt

# The same replay on a host build with coverage counters (-O0, so that a source branch is a
# branch of the binary). Fails when a line or branch of supervisor/step.cpp is not run by
# the traces and is not in tests/step_coverage_allowed.txt. See docs/correspondence.md.
build/coverage/trace_replay: tests/trace_replay.cpp supervisor/step.cpp supervisor/step.h common/params.h
	mkdir -p build/coverage
	$(CXX) -std=c++20 -O0 --coverage -Wall -Wextra -Werror -o $@ tests/trace_replay.cpp supervisor/step.cpp

# The directed traces by themselves (the start of build/trace.txt, without the random ones).
build/trace-directed.txt: lean/TraceGen.lean lean/Steadyhand/Step.lean lean/Steadyhand/Params.lean
	mkdir -p build
	cd lean && lake exe tracegen directed > ../build/trace-directed.txt

# Twice: on the whole trace file, then on the directed traces alone, so that no line or
# branch of step.cpp is left to the random traces only.
coverage: build/trace.txt build/trace-directed.txt build/coverage/trace_replay   ## every line and branch of step.cpp is run by the traces, and by the directed ones alone
	python3 tests/check_step_coverage.py
	@echo "the directed traces alone:"
	python3 tests/check_step_coverage.py --trace build/trace-directed.txt

build/qnx/trace_replay: tests/trace_replay.cpp supervisor/step.cpp supervisor/step.h common/params.h
	mkdir -p build/qnx
	$(QNX_CXX) $(QNX_CXXFLAGS) -o $@ tests/trace_replay.cpp supervisor/step.cpp

# Same traces, same test, built for QNX and run inside the guest. The guest's report
# must equal the host's line for line.
trace-qnx: build/trace.txt build/trace_replay build/qnx/trace_replay   ## replay inside the QNX guest
	gzip -kf -1 build/trace.txt
	$(GUEST_SCP) build/qnx/trace_replay build/trace.txt.gz root@127.0.0.1:/data/home/root/
	qnx/run-guest.sh ssh 'cd /data/home/root && gunzip -c trace.txt.gz | ./trace_replay' > build/qnx/replay.out
	./build/trace_replay < build/trace.txt > build/replay-host.out
	diff build/qnx/replay.out build/replay-host.out
	@head -1 build/qnx/replay.out; echo "guest report identical to host report"

QNX_BINS = build/qnx/supervisor build/qnx/producer build/qnx/force_fixture build/qnx/hand-sim \
           build/qnx/emg-resmgr build/qnx/emg_reader build/qnx/classifier build/qnx/launcher build/qnx/faultctl \
           build/qnx/scenario build/qnx/clock_probe build/qnx/cpu-load build/qnx/event_flood \
           build/qnx/secpol_target build/qnx/secpol_actor build/qnx/rogue
QNX_DEPS = common/messages.h common/params.h common/sched.h supervisor/step.h

build/qnx/supervisor: supervisor/wrapper.cpp supervisor/run_control.cpp supervisor/run_control.h \
                      supervisor/receipts.cpp supervisor/receipts.h \
                      supervisor/event_ring.cpp supervisor/event_ring.h supervisor/step.cpp $(QNX_DEPS)
	mkdir -p build/qnx
	$(QNX_CXX) $(QNX_CXXFLAGS) -o $@ supervisor/wrapper.cpp supervisor/run_control.cpp supervisor/receipts.cpp supervisor/event_ring.cpp supervisor/step.cpp

build/qnx/hand-sim: hand-sim/main.cpp hand-sim/plant.cpp hand-sim/plant.h hand-sim/telemetry.cpp hand-sim/telemetry.h $(QNX_DEPS)
	mkdir -p build/qnx
	$(QNX_CXX) $(QNX_CXXFLAGS) -o $@ hand-sim/main.cpp hand-sim/plant.cpp hand-sim/telemetry.cpp -lsocket

build/qnx/emg-resmgr: emg-resmgr/main.cpp emg-resmgr/replay.cpp emg-resmgr/replay.h common/emg_stream.h common/messages.h
	mkdir -p build/qnx
	$(QNX_CXX) $(QNX_CXXFLAGS) -o $@ emg-resmgr/main.cpp emg-resmgr/replay.cpp -lsecpol

build/qnx/classifier: classifier/main.cpp classifier/window.cpp classifier/window.h classifier/features.h \
                      classifier/model_eval.h classifier/hold.h common/model.h common/emg_stream.h common/messages.h
	mkdir -p build/qnx
	$(QNX_CXX) $(QNX_CXXFLAGS) -o $@ classifier/main.cpp classifier/window.cpp

build/qnx/launcher: launcher/main.cpp launcher/lifecycle.cpp launcher/lifecycle.h launcher/status_lines.cpp \
                    launcher/status_lines.h launcher/control.h common/messages.h common/params.h common/emg_stream.h common/sched.h
	mkdir -p build/qnx
	$(QNX_CXX) $(QNX_CXXFLAGS) -o $@ launcher/main.cpp launcher/lifecycle.cpp launcher/status_lines.cpp -lsecpol

build/qnx/faultctl: faultctl/main.cpp launcher/control.h launcher/lifecycle.h
	mkdir -p build/qnx
	$(QNX_CXX) $(QNX_CXXFLAGS) -o $@ faultctl/main.cpp -lsecpol

build/qnx/cpu-load: load/main.cpp launcher/control.h
	mkdir -p build/qnx
	$(QNX_CXX) $(QNX_CXXFLAGS) -o $@ load/main.cpp

build/qnx/emg_reader: common/emg_stream.h emg-resmgr/replay.h

# The scenario runner listens on a TCP port for hand-sim's telemetry.
build/qnx/scenario: fixtures/scenario.cpp launcher/control.h $(QNX_DEPS)
	mkdir -p build/qnx
	$(QNX_CXX) $(QNX_CXXFLAGS) -o $@ $< -lsocket -lsecpol

# Scenario policy-denied: what the classifier's type and user id are refused (docs/security.md).
build/qnx/rogue: fixtures/rogue.cpp common/emg_stream.h launcher/control.h
	mkdir -p build/qnx
	$(QNX_CXX) $(QNX_CXXFLAGS) -o $@ $< -lsecpol

# The T5h toy-policy probe (docs/qnx-feature-check.md); started by hand, in no scenario.
build/qnx/secpol_target build/qnx/secpol_actor: build/qnx/%: fixtures/%.cpp
	mkdir -p build/qnx
	$(QNX_CXX) $(QNX_CXXFLAGS) -o $@ $< -lsecpol

build/qnx/%: fixtures/%.cpp $(QNX_DEPS)
	mkdir -p build/qnx
	$(QNX_CXX) $(QNX_CXXFLAGS) -o $@ $<

qnx: $(QNX_BINS)                            ## cross-build the first-loop programs

# Run the first-loop scenarios in the guest; transcript and ordered logs come back to
# build/qnx/run/. SCENARIO=<name> runs one.
SCENARIO ?= all
scenarios: qnx
	qnx/run-scenarios.sh $(SCENARIO)

test-host: proofs trace coverage run-control receipts event-ring plant telemetry emg-replay classifier launcher status-lines model-parity   ## everything that runs without QNX
	python3 -m pytest tests -q

# Short reports for day-to-day use; full output lands in build/check/.
check:                                      ## host tests + guest scenarios, 5-line report
	@qnx/check.sh

check-host:                                 ## host tests only, short report
	@qnx/check.sh host

dashboard-check:                            ## dashboard layout in headless Chromium; screenshot in build/dashboard/
	@python3 tests/check_dashboard.py

status:                                     ## branch, working tree, guest, last check
	@qnx/check.sh status

# The demo: guest, launcher and bridge from one command (qnx/run.sh). This machine only.
# EMG=<file.emg> names another replay file than data/sample/replay_p18.emg; its .joins file
# lies beside it.
run: qnx                                    ## pipeline in the guest, bridge here; prints the page's address (EMG=<file.emg>: another replay file)
	@qnx/run.sh start $(EMG)

# Timing distributions of the unloaded real pipeline (qnx/measure.sh, docs/qemu-timing.md):
# restarts the guest, five valid runs of 120 s, report written anew under build/measure/baseline/.
# Not part of `make check`. Chooses no limit. This machine only.
measure: qnx                                ## baseline timing series in the guest; report in build/measure/baseline/
	@qnx/measure.sh baseline

# The same quantities under the starvation load (qnx/measure.sh load, docs/qemu-timing.md):
# restarts the guest, five valid runs of 120 s with 10 loads each, report written anew under
# build/measure/load/. Not part of `make check`. Chooses no limit. This machine only.
measure-load: qnx                           ## timing series under the starvation load; report in build/measure/load/
	@qnx/measure.sh load

# The same quantities under a flood of refused event requests (qnx/measure.sh events,
# fixtures/event_flood.cpp, docs/qemu-timing.md): restarts the guest, five valid runs of 120 s
# with 10 floods each, report written anew under build/measure/events/. Not part of `make check`.
# Chooses no limit. This machine only.
measure-events: qnx                         ## timing series under refused event requests; report in build/measure/events/
	@qnx/measure.sh events

# The event-request flood at rising rates (qnx/flood-ladder.sh, docs/qemu-timing.md): per rate
# one series of `qnx/measure.sh events` with FLOOD_RATE on a fresh guest, 2 valid runs of 120 s
# with 10 floods each; summary by tests/flood_ladder.py under build/measure/ladder/. Not part of
# `make check`. Chooses no limit. This machine only. About 40 minutes.
measure-ladder: qnx                         ## event-request flood at rising rates; summary in build/measure/ladder/
	@qnx/flood-ladder.sh

# The EMG stream under classifier starvation (qnx/run-scenarios.sh starve-emg, docs/scheduling.md):
# restarts the guest, three arms of 20 valid runs, report written anew under
# build/measure/starve-emg/. Not part of `make check`. Chooses nothing. This machine only.
starve-emg: qnx                             ## starvation series in the guest; report in build/measure/starve-emg/
	@qnx/run-scenarios.sh starve-emg

# Arm B of that series under the kernel tracer (qnx/run-scenarios.sh starve-trace, docs/trace.md):
# restarts the guest, five valid runs, each capture printed and read by tests/trace_lift.py,
# report written anew under build/measure/starve-trace/. Not part of `make check`. Order and
# priorities only. This machine only.
starve-trace: qnx                           ## arm B under the kernel tracer; report in build/measure/starve-trace/
	@qnx/run-scenarios.sh starve-trace

# A recording of a run (host/sessions/, written by `make run`) on the page. Needs no QNX.
replay:                                     ## make replay REC=<file>: a recorded run as TELEMETRY REPLAY
	@test -n "$(REC)" || { echo "usage: make replay REC=<recording under host/sessions/>" >&2; exit 2; }
	@python3 host/bridge.py --replay "$(REC)"

guest-up:                                   ## start the guest if needed, wait for it, push the security policy
	@qnx/check.sh guest-up

guest-down:
	@qnx/run-guest.sh stop && echo "guest      stopped"

clean:
	rm -rf build
