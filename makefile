CC      ?= gcc
CFLAGS  = -Wall -Wextra -g -pthread -Icommon -I. -MMD -MP
LDFLAGS = -pthread

COMMON_SRC := $(wildcard common/*.c)
SCHED_SRC  := $(wildcard src/scheduler/*.c)
WORKER_SRC := $(wildcard src/worker/*.c)
CLIENT_SRC := $(wildcard src/client/*.c)

COMMON_OBJ := $(COMMON_SRC:%.c=build/%.o)
SCHED_OBJ  := $(SCHED_SRC:%.c=build/%.o)
WORKER_OBJ := $(WORKER_SRC:%.c=build/%.o)
CLIENT_OBJ := $(CLIENT_SRC:%.c=build/%.o)

all: scheduler worker client

scheduler: $(SCHED_OBJ) $(COMMON_OBJ)
	$(CC) -o $@ $^ $(LDFLAGS)
worker: $(WORKER_OBJ) $(COMMON_OBJ)
	$(CC) -o $@ $^ $(LDFLAGS)
client: $(CLIENT_OBJ) $(COMMON_OBJ)
	$(CC) -o $@ $^ $(LDFLAGS)

build/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -rf build
	rm -f scheduler worker client

.PHONY: all clean
-include $(shell find build -name '*.d' 2>/dev/null)