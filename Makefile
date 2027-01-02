# Shortcuts for building and running OpenTTD in Docker, see docker/.
# make build makes the game only; make build ARGS="all" adds what ctest needs.
# Extra arguments: make build ARGS="-j 4 openttd", make run ARGS="-g save.sav"
# AI against AI test: make ai-test ARGS="--maps 2 --years 4", see docs/ai_test.md
# AI that builds the railway of a plan: make plan-ai-test, see docs/plan_ai.md

.PHONY: build run ai-test plan-ai-test

build:
	docker/build.sh $(ARGS)

run:
	docker/run.sh $(ARGS)

ai-test:
	docker/ai_test.sh $(ARGS)

plan-ai-test:
	AI_TEST=plan.py docker/ai_test.sh $(ARGS)
