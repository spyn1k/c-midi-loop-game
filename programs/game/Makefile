LIB = ../../lib
INCLUDE = ../../include
MODULES = ../../modules

CC = gcc
CFLAGS = -Wall -Werror -g -I$(INCLUDE)
LDFLAGS = -lm

OBJS = game.o interface.o $(MODULES)/state.o $(LIB)/k08.a $(LIB)/k08midi.a $(LIB)/libraylib.a
EXEC = game
ARGS =

include $(LIB)/libraylib.mk
include $(LIB)/k08midi.mk

all: $(EXEC)

$(EXEC): $(OBJS)
	$(CC) $(OBJS) -o $(EXEC) $(LDFLAGS)

$(LIB)/%.a:
	$(MAKE) -C $(LIB) $*.a
	
clean:
	rm -f $(OBJS) $(EXEC)

run: $(EXEC)
	./$(EXEC) $(ARGS)