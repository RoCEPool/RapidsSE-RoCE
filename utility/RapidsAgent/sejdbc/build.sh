#!/usr/bin/env bash
# Builds rapidsse-jdbc-<version>.jar with the JDK alone (no build tool, no dependencies).
#   ./build.sh          compile and package
#   ./build.sh test     also run the tests against a RapidsSE node (SE_HOST, SE_PORT; default 127.0.0.1:9123)
set -euo pipefail
cd "$(dirname "$0")"
VERSION=$(sed -n 's/.*String VERSION = "\(.*\)";.*/\1/p' src/main/java/io/rocepool/rapidsse/jdbc/Driver.java)
JAR="build/rapidsse-jdbc-${VERSION}.jar"
rm -rf build/classes build/test && mkdir -p build/classes build/test
javac --release 11 -Xlint:all,-deprecation,-serial -d build/classes $(find src/main/java -name '*.java')
cp -r src/main/resources/. build/classes/
printf 'Implementation-Title: RapidsSE-RoCE JDBC Driver\nImplementation-Version: %s\nAutomatic-Module-Name: io.rocepool.rapidsse.jdbc\n' "$VERSION" > build/manifest.txt
jar --create --file "$JAR" --manifest build/manifest.txt -C build/classes .
echo "built $JAR ($(wc -c < "$JAR") bytes)"
if [ "${1:-}" = "test" ]; then
  javac -cp "$JAR" -d build/test $(find src/test/java -name '*.java')
  java -cp "$JAR:build/test" DriverTest "${SE_HOST:-127.0.0.1}" "${SE_PORT:-9123}"
fi
