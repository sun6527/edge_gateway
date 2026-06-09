# ============================================================================
# 工业物联网边缘智能网关 — Makefile
# ============================================================================

CC      := gcc
CFLAGS  := -Wall -Wextra -std=gnu11 -O2 -g
LDFLAGS := -lmodbus -lmosquitto -lsqlite3 -lpthread -lrt

# 目录
SRCDIR  := src
INCDIR  := include
OBJDIR  := build/obj
BINDIR  := build

# 源文件
SRCS := $(wildcard $(SRCDIR)/*.c)
OBJS := $(patsubst $(SRCDIR)/%.c, $(OBJDIR)/%.o, $(SRCS))
TARGET := $(BINDIR)/edge_gateway

# 环境检测
UNAME_S := $(shell uname -s 2>/dev/null)

ifeq ($(UNAME_S), Linux)
	CFLAGS += -D_POSIX_C_SOURCE=200809L
endif

# 默认目标
.PHONY: all clean run debug help

all: $(TARGET)

$(TARGET): $(OBJS)
	@mkdir -p $(BINDIR)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)
	@echo "  BUILD  $@"
	@echo "  Run: ./$< (or ./$< sim)"

$(OBJDIR)/%.o: $(SRCDIR)/%.c
	@mkdir -p $(OBJDIR)
	$(CC) $(CFLAGS) -I$(INCDIR) -c -o $@ $<
	@echo "  CC     $<"

# 生成依赖
depend:
	@$(CC) -I$(INCDIR) -MM $(SRCS) > .depend

-include .depend

# debug 模式
debug: CFLAGS += -DDEBUG -O0 -ggdb3
debug: clean all

# 运行模拟模式
run: all
	./$(TARGET) sim

# 清理
clean:
	rm -rf $(OBJDIR) $(BINDIR) *.db *.log
	@echo "  CLEAN"

# 帮助
help:
	@echo "Usage:"
	@echo "  make         编译项目"
	@echo "  make run     编译并运行 (模拟模式)"
	@echo "  make debug   编译调试版本"
	@echo "  make clean   清理"
	@echo ""
	@echo "Dependencies:"
	@echo "  libmodbus-dev"
	@echo "  libmosquitto-dev"
	@echo "  libsqlite3-dev"
	@echo "  pthread"
