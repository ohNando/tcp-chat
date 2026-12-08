# ----- Toolchain -----
CC      = gcc
SODIUM_CFLAGS := $(shell pkg-config --cflags libsodium)
SODIUM_LIBS   := $(shell pkg-config --libs libsodium)
SQLITE_CFLAGS := $(shell pkg-config --cflags sqlite3)
SQLITE_LIBS   := $(shell pkg-config --libs sqlite3)

# Optimize by default; `make OPT=-O0` for step-by-step debugging.
OPT    ?= -O2
CFLAGS  = $(OPT) -g -Wall -Wextra -Werror -I./include -MMD -MP $(SODIUM_CFLAGS) $(SQLITE_CFLAGS)
LDLIBS  = $(SODIUM_LIBS)
# Only the server stores messages; the clients do not need SQLite.
SERVER_LDLIBS = $(LDLIBS) $(SQLITE_LIBS)

# ----- Directories -----
SRC_DIR = src
OBJ_DIR = lib
BIN_DIR = bin

# ----- Binaries -----
SERVER_BIN = $(BIN_DIR)/server
CLIENT_BIN = $(BIN_DIR)/client
BENCH_BIN  = $(BIN_DIR)/bench

# ----- Objects -----
COMMON_OBJ = $(OBJ_DIR)/utility.o $(OBJ_DIR)/network.o
PROTO_OBJ  = $(OBJ_DIR)/bytebuf.o $(OBJ_DIR)/frame.o $(OBJ_DIR)/framer.o $(OBJ_DIR)/message.o $(OBJ_DIR)/validate.o
CORE_OBJ   = $(OBJ_DIR)/conn.o $(OBJ_DIR)/room.o $(OBJ_DIR)/store.o $(OBJ_DIR)/ratelimit.o $(OBJ_DIR)/guard.o
WEB_OBJ    = $(OBJ_DIR)/sha1.o $(OBJ_DIR)/http.o $(OBJ_DIR)/ws.o
CRYPTO_OBJ = $(OBJ_DIR)/config.o $(OBJ_DIR)/identity.o $(OBJ_DIR)/handshake.o $(OBJ_DIR)/secure.o $(OBJ_DIR)/known_servers.o $(OBJ_DIR)/dm.o $(OBJ_DIR)/account.o
SERVER_OBJ = $(OBJ_DIR)/server.o $(COMMON_OBJ) $(PROTO_OBJ) $(CORE_OBJ) $(CRYPTO_OBJ) $(WEB_OBJ)
CLIENT_OBJ = $(OBJ_DIR)/client.o $(COMMON_OBJ) $(PROTO_OBJ) $(CRYPTO_OBJ)
DEPS       = $(wildcard $(OBJ_DIR)/*.d $(BIN_DIR)/*.d $(TEST_BIN_DIR)/*.d)

# ----- Tests -----
# Modules without a main(), linked into every test binary.
TEST_DIR     = tests
TEST_BIN_DIR = $(TEST_DIR)/bin
MODULE_OBJ   = $(COMMON_OBJ) $(PROTO_OBJ) $(CORE_OBJ) $(CRYPTO_OBJ) $(WEB_OBJ)
TEST_SRC     = $(wildcard $(TEST_DIR)/test_*.c)
TEST_BINS    = $(patsubst $(TEST_DIR)/%.c,$(TEST_BIN_DIR)/%,$(TEST_SRC))

# ----- Defaults for run targets -----
PORT      = 8080
WS_PORT   = 8081
WEB_ROOT  = ../Web/dist
SERVER_IP = 127.0.0.1

.PHONY: all build bench test memcheck run-server run-client clean

all: build

build: $(SERVER_BIN) $(CLIENT_BIN) $(BENCH_BIN)

bench: $(BENCH_BIN)

$(OBJ_DIR) $(BIN_DIR) $(TEST_BIN_DIR):
	mkdir -p $@

$(OBJ_DIR)/%.o: $(SRC_DIR)/%.c | $(OBJ_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(SERVER_BIN): $(SERVER_OBJ) | $(BIN_DIR)
	$(CC) -o $@ $^ $(SERVER_LDLIBS)

$(CLIENT_BIN): $(CLIENT_OBJ) | $(BIN_DIR)
	$(CC) -o $@ $^ $(LDLIBS)

# Load generator: see tools/bench.c for usage.
$(BENCH_BIN): tools/bench.c $(PROTO_OBJ) $(CRYPTO_OBJ) | $(BIN_DIR)
	$(CC) $(CFLAGS) -o $@ $< $(PROTO_OBJ) $(CRYPTO_OBJ) $(LDLIBS)

$(TEST_BIN_DIR)/%: $(TEST_DIR)/%.c $(MODULE_OBJ) | $(TEST_BIN_DIR)
	$(CC) $(CFLAGS) -I./$(TEST_DIR) -o $@ $< $(MODULE_OBJ) $(SERVER_LDLIBS)

test: $(TEST_BINS)
	@status=0; for t in $(TEST_BINS); do echo "$$t"; ./$$t || status=1; done; exit $$status

# Runs every test under valgrind; fails on any memory error or leak.
memcheck: $(TEST_BINS)
	@status=0; for t in $(TEST_BINS); do echo "$$t"; \
		DEBUGINFOD_URLS= valgrind -q --leak-check=full --error-exitcode=9 ./$$t >/dev/null || status=1; \
	done; exit $$status

run-server: $(SERVER_BIN)
	$(SERVER_BIN) -p $(PORT) -w $(WS_PORT) $(if $(wildcard $(WEB_ROOT)),-d $(WEB_ROOT))

run-client: $(CLIENT_BIN)
	$(CLIENT_BIN) $(SERVER_IP) $(PORT)

clean:
	rm -rf $(OBJ_DIR)/*.o $(OBJ_DIR)/*.d $(BIN_DIR) $(TEST_BIN_DIR)

-include $(DEPS)
