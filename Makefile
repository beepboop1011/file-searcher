CXX      = g++
CXXFLAGS = -std=c++17 -O2 -Wall -Wextra -march=native -pthread
LDFLAGS  = -pthread

TARGET = fsearch
SRCS   = main.cpp searcher.cpp
OBJS   = $(SRCS:.cpp=.o)
HDRS   = work_queue.h searcher.h

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CXX) $(LDFLAGS) -o $@ $^

main.o: main.cpp $(HDRS)
searcher.o: searcher.cpp $(HDRS)

%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c -o $@ $<

clean:
	rm -f $(OBJS) $(TARGET)

.PHONY: all clean
