# Ask Claude (fork) host tests. The text extractor is checked against the
# reader's own layout engine, so this target builds the same parser sources
# as test/chapter_html_slim_parser.
set(PARSER_TEST_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../chapter_html_slim_parser)

add_executable(ClaudeTextExtractorTest
  ClaudeTextExtractorTest.cpp
  ClaudeParserStubs.cpp
  ${REPO_ROOT}/src/fork/claude/ClaudeTextExtractor.cpp
  ${REPO_ROOT}/lib/Epub/Epub/htmlEntities.cpp
  ${REPO_ROOT}/lib/Epub/Epub/Page.cpp
  ${REPO_ROOT}/lib/Epub/Epub/blocks/TextBlock.cpp
  ${REPO_ROOT}/lib/Epub/Epub/CjkBreaks.cpp
  ${REPO_ROOT}/lib/MiniBidi/BidiUtils.cpp
  ${REPO_ROOT}/lib/MiniBidi/minibidi.c
  ${REPO_ROOT}/lib/Epub/Epub/parsers/ChapterHtmlSlimParser.cpp
  ${REPO_ROOT}/lib/Epub/Epub/css/CssParser.cpp
  ${REPO_ROOT}/lib/Epub/Epub/ParsedText.cpp
  ${REPO_ROOT}/lib/Epub/Epub/WordStore.cpp
  ${REPO_ROOT}/lib/Epub/Epub/converters/ImageDimsProbe.cpp
  ${REPO_ROOT}/lib/Epub/Epub/converters/ImageToFramebufferDecoder.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
)

target_compile_definitions(ClaudeTextExtractorTest PRIVATE FORK_ASK_CLAUDE=1)

target_include_directories(ClaudeTextExtractorTest PRIVATE
  ${PARSER_TEST_DIR}/stubs
  ${REPO_ROOT}/src
  ${REPO_ROOT}/lib
  ${REPO_ROOT}/lib/Epub
  ${REPO_ROOT}/lib/Epub/Epub
  ${REPO_ROOT}/lib/Epub/Epub/parsers
  ${REPO_ROOT}/lib/Epub/Epub/css
  ${REPO_ROOT}/lib/AsciiText
  ${REPO_ROOT}/lib/EpdFont
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/lib/Memory
  ${REPO_ROOT}/lib/Serialization
  ${REPO_ROOT}/lib/MiniBidi
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/XmlParserUtils
)

target_link_libraries(ClaudeTextExtractorTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
  expat
)

gtest_discover_tests(ClaudeTextExtractorTest)

# Request builder, stream parser and price table. ArduinoJson is header-only;
# the version matches platformio.ini.
FetchContent_Declare(
  arduinojson
  GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git
  GIT_TAG v7.4.2
)
FetchContent_MakeAvailable(arduinojson)

add_executable(ClaudeRequestTest
  ClaudeRequestTest.cpp
  ${REPO_ROOT}/src/fork/claude/ClaudeRequest.cpp
  ${REPO_ROOT}/src/fork/claude/ClaudeStream.cpp
  ${REPO_ROOT}/src/fork/claude/ClaudeModels.cpp
)

target_compile_definitions(ClaudeRequestTest PRIVATE FORK_ASK_CLAUDE=1)

target_include_directories(ClaudeRequestTest PRIVATE ${arduinojson_SOURCE_DIR}/src)

target_link_libraries(ClaudeRequestTest PRIVATE
  crosspoint_test_common
  GTest::gtest_main
)

gtest_discover_tests(ClaudeRequestTest)
