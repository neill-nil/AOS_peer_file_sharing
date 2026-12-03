CXX      = g++
CXXFLAGS = -Wall -Wextra -O2 -std=c++17 -pthread -Iinclude
LDFLAGS  = -pthread -lcrypto

SRC = $(wildcard src/*.cpp)
OBJ = $(SRC:.cpp=.o)
TARGET = client

all: $(TARGET)

$(TARGET): $(OBJ)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(LDFLAGS)

src/%.o: src/%.cpp $(wildcard include/*.hpp)
	$(CXX) $(CXXFLAGS) -c $< -o $@

clean:
	rm -f $(OBJ) $(TARGET)

.PHONY: all clean
