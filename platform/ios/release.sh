#!/bin/sh
set -ex
version=${CSOUND_VERSION:-$(cmake -P ../../cmake/CsoundVersion.cmake)}
zip -r "Csound-For-iOS-$version.zip" Csound-For-iOS
