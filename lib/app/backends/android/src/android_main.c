// The call of the program's main(), which C++ does not allow.

int main(int argc, char** argv);

int prAndroidCallMain(int argc, char** argv);

int prAndroidCallMain(int argc, char** argv) {
    return main(argc, argv);
}
