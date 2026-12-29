TEMPLATE = app
TARGET = waveform_viewer
QT += gui network
greaterThan(QT_MAJOR_VERSION, 4): QT += widgets
INCLUDEPATH += ../tests/testcases/test1
SOURCES += main.cpp ../tests/testcases/test1/waveform_shm.c
LIBS += -lrt
