class InlineCommand {
public:
    InlineCommand(int n) : value(n) {}
    int value;
};
void run() { InlineCommand(1); }
