CC      = gcc
CFLAGS  = -std=c11 -Wall -Wextra -Werror -Wpedantic -Wshadow -g -O0 \
          -pthread \
          -fsanitize=address,undefined -fno-omit-frame-pointer
TARGET  = sergw
OBJS    = main.o parser.o serial.o ringbuf.o engine.o mqtt.o mqtt_client.o

.PHONY: all clean test unit ring tsan engine-test

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS)

main.o: main.c parser.h serial.h engine.h mqtt_client.h
	$(CC) $(CFLAGS) -c -o $@ main.c

parser.o: parser.c parser.h
	$(CC) $(CFLAGS) -c -o $@ parser.c

serial.o: serial.c serial.h
	$(CC) $(CFLAGS) -c -o $@ serial.c

ringbuf.o: ringbuf.c ringbuf.h
	$(CC) $(CFLAGS) -c -o $@ ringbuf.c

engine.o: engine.c engine.h ringbuf.h
	$(CC) $(CFLAGS) -c -o $@ engine.c

mqtt.o: mqtt.c mqtt.h
	$(CC) $(CFLAGS) -c -o $@ mqtt.c

mqtt_client.o: mqtt_client.c mqtt_client.h mqtt.h
	$(CC) $(CFLAGS) -c -o $@ mqtt_client.c

# BUG-10 修复：clean 只删构建产物，不删生成的数据文件 test.bin
clean:
	rm -f $(OBJS) $(TARGET) test_units \
	      test_ringbuf test_ringbuf_tsan test_engine \
	      test_mqtt test_connect test_publish

test.bin: gen_test.py
	python3 gen_test.py

test: $(TARGET) test.bin
	./$(TARGET) -f test.bin

unit: parser.o
	$(CC) $(CFLAGS) -I. -o test_units test_units.c parser.o
	./test_units

ring: test_ringbuf
	./test_ringbuf

test_ringbuf: test_ringbuf.c ringbuf.o
	$(CC) $(CFLAGS) -I. -o $@ test_ringbuf.c ringbuf.o

tsan: test_ringbuf_tsan
	./test_ringbuf_tsan

test_ringbuf_tsan: test_ringbuf.c ringbuf.c ringbuf.h
	$(CC) -std=c11 -Wall -Wextra -Werror -Wpedantic -Wshadow -g -O1 \
	      -pthread -fsanitize=thread -I. \
	      -o $@ test_ringbuf.c ringbuf.c

# 不需要硬件、不需要串口
engine-test: test_engine
	./test_engine

test_engine: test_engine.c engine.o ringbuf.o
	$(CC) $(CFLAGS) -I. -o $@ test_engine.c engine.o ringbuf.o

# ---- 三模型对比（性能测试：必须关掉 sanitizer）----
BENCH_CFLAGS = -std=c11 -Wall -Wextra -Wpedantic -O2 -pthread \
               -D_POSIX_C_SOURCE=200809L -Ibench -I.

bench: model_thread model_select model_epoll

model_thread: bench/model_thread.c bench/bench_common.h \
              engine.c ringbuf.c parser.c serial.c
	$(CC) $(BENCH_CFLAGS) -o $@ bench/model_thread.c \
	      engine.c ringbuf.c parser.c serial.c

model_select: bench/model_select.c bench/bench_common.h parser.c serial.c
	$(CC) $(BENCH_CFLAGS) -o $@ bench/model_select.c parser.c serial.c

model_epoll: bench/model_epoll.c bench/bench_common.h parser.c serial.c
	$(CC) $(BENCH_CFLAGS) -o $@ bench/model_epoll.c parser.c serial.c

lines:
	@echo "thread: $$(wc -l < bench/model_thread.c) 行"
	@echo "select: $$(wc -l < bench/model_select.c) 行"
	@echo "epoll:  $$(wc -l < bench/model_epoll.c) 行"

.PHONY: bench lines

# ---- M4: MQTT 编码器 ----
mqtt-test: test_mqtt
	./test_mqtt

test_mqtt: test_mqtt.c mqtt.c mqtt.h
	$(CC) $(CFLAGS) -o $@ test_mqtt.c mqtt.c

.PHONY: mqtt-test

# ---- M4: TCP 连接 ----
mqtt-connect: test_connect
	./test_connect 127.0.0.1 1883

test_connect: test_connect.c mqtt_client.c mqtt.c mqtt.h mqtt_client.h
	$(CC) $(CFLAGS) -o $@ test_connect.c mqtt_client.c mqtt.c

.PHONY: mqtt-connect

# ---- M4: PUBLISH ----
mqtt-publish: test_publish
	./test_publish 127.0.0.1 1883

test_publish: test_publish.c mqtt_client.c mqtt.c mqtt.h mqtt_client.h
	$(CC) $(CFLAGS) -o $@ test_publish.c mqtt_client.c mqtt.c

.PHONY: mqtt-publish