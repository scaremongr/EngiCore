# Tests never read or change the settings of the person who runs them.
SOURCES += $$PWD/AiTestIsolation.cpp
win32: LIBS += -ladvapi32
