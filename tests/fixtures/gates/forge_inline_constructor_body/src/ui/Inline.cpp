class InlineCommand {
public:
    InlineCommand(int n) : value(n) { InlineCommand(2); }
    int value;
};
void run() { stack.executeCommand(std::make_unique<InlineCommand>(1)); }
