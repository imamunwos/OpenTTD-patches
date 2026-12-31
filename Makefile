# Shortcuts for building and running OpenTTD in Docker, see docker/.
# Extra arguments: make build ARGS="openttd", make run ARGS="-g save.sav"

.PHONY: build run

build:
	docker/build.sh $(ARGS)

run:
	docker/run.sh $(ARGS)
