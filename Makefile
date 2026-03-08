CC := clang
CFLAGS := -g -Wall -Werror -Wno-unused-function -Wno-unused-variable

all: pollchat

clean:
	rm -f pollchat

pollchat: pollchat.c message.h message.c ui.c ui.h 
	$(CC) $(CFLAGS) -o pollchat pollchat.c ui.c message.c -lform -lncurses -lpthread 

zip:
	@echo "Generating pollchat.zip file to submit to Gradescope..."
	@zip -q -r pollchat.zip . -x .git/\* .vscode/\* .clang-format .gitignore pollchat
	@echo "Done. Please upload pollchat.zip to Gradescope."
