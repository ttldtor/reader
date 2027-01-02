// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include <string_view>

namespace reader_pdf::detail {
// Original normalized centerlines. X is 0..100 across the advance minus side
// bearings. Y is in 1/1000 em, including negative descenders. M/L/Q/Z have
// their usual move, line, quadratic and close meanings. No external outlines
// or font programs are included.
inline std::string_view standardGlyphPath(char code) {
  switch (code) {
  case '0':
    return "M 50 710 Q 0 710 0 350 Q 0 -10 50 -10 Q 100 -10 100 350 Q 100 710 50 710 Z";
  case '1':
    return "M 8 550 L 58 700 L 58 0 M 15 0 L 100 0";
  case '2':
    return "M 0 535 Q 0 710 50 710 Q 100 710 100 550 Q 100 445 62 335 Q 12 190 0 0 L 100 0";
  case '3':
    return "M 0 600 Q 18 710 50 710 Q 100 710 100 535 Q 100 360 45 360 M 45 360 Q 100 360 100 175 Q 100 -10 50 -10 Q "
           "17 -10 0 100";
  case '4':
    return "M 76 0 L 76 700 L 0 205 L 100 205";
  case '5':
    return "M 100 700 L 8 700 L 0 380 Q 25 450 50 450 Q 100 450 100 220 Q 100 -10 50 -10 Q 16 -10 0 100";
  case '6':
    return "M 100 600 Q 80 710 50 710 Q 0 710 0 310 Q 0 -10 50 -10 Q 100 -10 100 215 Q 100 440 50 440 Q 15 440 0 285";
  case '7':
    return "M 0 700 L 100 700 L 30 0";
  case '8':
    return "M 50 355 Q 0 355 0 535 Q 0 710 50 710 Q 100 710 100 535 Q 100 355 50 355 Z M 50 355 Q 0 355 0 175 Q 0 -10 "
           "50 -10 Q 100 -10 100 175 Q 100 355 50 355 Z";
  case '9':
    return "M 0 100 Q 20 -10 50 -10 Q 100 -10 100 390 Q 100 710 50 710 Q 0 710 0 485 Q 0 260 50 260 Q 85 260 100 415";
  case 'A':
    return "M 0 0 L 50 700 L 100 0 M 18 250 L 82 250";
  case 'B':
    return "M 0 0 L 0 700 L 50 700 Q 100 700 100 525 Q 100 350 50 350 L 0 350 M 50 350 Q 100 350 100 175 Q 100 0 50 0 "
           "L 0 0";
  case 'C':
    return "M 100 605 Q 72 710 43 710 Q 0 710 0 350 Q 0 -10 43 -10 Q 72 -10 100 95";
  case 'D':
    return "M 0 0 L 0 700 L 38 700 Q 100 700 100 350 Q 100 0 38 0 L 0 0 Z";
  case 'E':
    return "M 100 700 L 0 700 L 0 0 L 100 0 M 0 355 L 85 355";
  case 'F':
    return "M 0 0 L 0 700 L 100 700 M 0 355 L 85 355";
  case 'G':
    return "M 100 590 Q 76 710 46 710 Q 0 710 0 350 Q 0 -10 46 -10 Q 76 -10 100 90 L 100 330 L 58 330";
  case 'H':
    return "M 0 0 L 0 700 M 100 0 L 100 700 M 0 350 L 100 350";
  case 'I':
    return "M 0 700 L 100 700 M 50 700 L 50 0 M 0 0 L 100 0";
  case 'J':
    return "M 100 700 L 100 170 Q 100 -10 44 -10 Q 0 -10 0 155";
  case 'K':
    return "M 0 0 L 0 700 M 100 700 L 0 285 M 38 440 L 100 0";
  case 'L':
    return "M 0 700 L 0 0 L 100 0";
  case 'M':
    return "M 0 0 L 0 700 L 50 130 L 100 700 L 100 0";
  case 'N':
    return "M 0 0 L 0 700 L 100 0 L 100 700";
  case 'O':
    return "M 50 710 Q 0 710 0 350 Q 0 -10 50 -10 Q 100 -10 100 350 Q 100 710 50 710 Z";
  case 'P':
    return "M 0 0 L 0 700 L 50 700 Q 100 700 100 520 Q 100 340 50 340 L 0 340";
  case 'Q':
    return "M 50 710 Q 0 710 0 350 Q 0 -10 50 -10 Q 100 -10 100 350 Q 100 710 50 710 Z M 58 150 L 105 -60";
  case 'R':
    return "M 0 0 L 0 700 L 50 700 Q 100 700 100 520 Q 100 340 50 340 L 0 340 M 48 340 L 100 0";
  case 'S':
    return "M 100 600 Q 83 710 50 710 Q 0 710 0 525 Q 0 405 50 350 Q 100 295 100 165 Q 100 -10 50 -10 Q 15 -10 0 100";
  case 'T':
    return "M 0 700 L 100 700 M 50 700 L 50 0";
  case 'U':
    return "M 0 700 L 0 200 Q 0 -10 50 -10 Q 100 -10 100 200 L 100 700";
  case 'V':
    return "M 0 700 L 50 0 L 100 700";
  case 'W':
    return "M 0 700 L 24 0 L 50 520 L 76 0 L 100 700";
  case 'X':
    return "M 0 700 L 100 0 M 0 0 L 100 700";
  case 'Y':
    return "M 0 700 L 50 360 L 100 700 M 50 360 L 50 0";
  case 'Z':
    return "M 0 700 L 100 700 L 0 0 L 100 0";
  case 'a':
    return "M 4 410 Q 15 510 50 510 Q 96 510 96 350 L 96 0 M 96 340 Q 60 340 25 300 Q 0 270 0 140 Q 0 -10 42 -10 Q 76 "
           "-10 96 120";
  case 'b':
    return "M 0 0 L 0 720 M 0 375 Q 20 510 51 510 Q 100 510 100 250 Q 100 -10 51 -10 Q 20 -10 0 125";
  case 'c':
    return "M 100 410 Q 79 510 48 510 Q 0 510 0 250 Q 0 -10 48 -10 Q 79 -10 100 90";
  case 'd':
    return "M 100 0 L 100 720 M 100 375 Q 80 510 49 510 Q 0 510 0 250 Q 0 -10 49 -10 Q 80 -10 100 125";
  case 'e':
    return "M 0 270 L 100 270 Q 100 510 50 510 Q 0 510 0 250 Q 0 -10 50 -10 Q 82 -10 100 90";
  case 'f':
    return "M 40 0 L 40 560 Q 40 720 86 720 L 100 720 M 0 500 L 100 500";
  case 'g':
    return "M 100 500 L 100 -30 Q 100 -210 48 -210 Q 12 -210 0 -110 M 100 375 Q 80 510 49 510 Q 0 510 0 250 Q 0 -10 49 "
           "-10 Q 80 -10 100 125";
  case 'h':
    return "M 0 0 L 0 720 M 0 360 Q 25 510 55 510 Q 100 510 100 330 L 100 0";
  case 'i':
    return "M 50 0 L 50 500 M 50 675 L 50 680";
  case 'j':
    return "M 78 500 L 78 -40 Q 78 -210 20 -210 L 0 -210 M 78 675 L 78 680";
  case 'k':
    return "M 0 0 L 0 720 M 100 500 L 0 150 M 42 300 L 100 0";
  case 'l':
    return "M 45 720 L 45 75 Q 45 0 100 0";
  case 'm':
    return "M 0 0 L 0 500 M 0 365 Q 13 510 26 510 Q 50 510 50 335 L 50 0 M 50 365 Q 63 510 76 510 Q 100 510 100 335 L "
           "100 0";
  case 'n':
    return "M 0 0 L 0 500 M 0 360 Q 25 510 55 510 Q 100 510 100 330 L 100 0";
  case 'o':
    return "M 50 510 Q 0 510 0 250 Q 0 -10 50 -10 Q 100 -10 100 250 Q 100 510 50 510 Z";
  case 'p':
    return "M 0 -210 L 0 500 M 0 375 Q 20 510 51 510 Q 100 510 100 250 Q 100 -10 51 -10 Q 20 -10 0 125";
  case 'q':
    return "M 100 -210 L 100 500 M 100 375 Q 80 510 49 510 Q 0 510 0 250 Q 0 -10 49 -10 Q 80 -10 100 125";
  case 'r':
    return "M 0 0 L 0 500 M 0 330 Q 25 510 75 510 L 100 510";
  case 's':
    return "M 100 420 Q 80 510 48 510 Q 0 510 0 380 Q 0 285 50 250 Q 100 215 100 115 Q 100 -10 50 -10 Q 17 -10 0 80";
  case 't':
    return "M 40 675 L 40 100 Q 40 -10 80 -10 L 100 0 M 0 500 L 100 500";
  case 'u':
    return "M 0 500 L 0 170 Q 0 -10 44 -10 Q 75 -10 100 140 M 100 500 L 100 0";
  case 'v':
    return "M 0 500 L 50 0 L 100 500";
  case 'w':
    return "M 0 500 L 24 0 L 50 380 L 76 0 L 100 500";
  case 'x':
    return "M 0 500 L 100 0 M 0 0 L 100 500";
  case 'y':
    return "M 0 500 L 50 0 M 100 500 L 40 -105 Q 29 -210 0 -210";
  case 'z':
    return "M 0 500 L 100 500 L 0 0 L 100 0";
  case '!':
    return "M 50 700 L 50 195 M 50 25 L 50 30";
  case '"':
    return "M 20 700 L 20 475 M 80 700 L 80 475";
  case '#':
    return "M 35 730 L 15 -30 M 85 730 L 65 -30 M 0 480 L 100 480 M 0 230 L 100 230";
  case '$':
    return "M 100 600 Q 83 710 50 710 Q 0 710 0 525 Q 0 405 50 350 Q 100 295 100 165 Q 100 -10 50 -10 Q 15 -10 0 100 M "
           "50 790 L 50 -90";
  case '%':
    return "M 0 0 L 100 700 M 20 710 Q 0 710 0 545 Q 0 380 20 380 Q 40 380 40 545 Q 40 710 20 710 Z M 80 320 Q 60 320 "
           "60 155 Q 60 -10 80 -10 Q 100 -10 100 155 Q 100 320 80 320 Z";
  case '&':
    return "M 100 0 L 18 480 Q 0 580 20 670 Q 40 750 60 670 Q 80 580 40 420 Q 0 270 0 145 Q 0 -10 42 -10 Q 88 -10 100 "
           "320";
  case '\'':
    return "M 50 700 L 50 475";
  case '(':
    return "M 100 760 Q 0 570 0 270 Q 0 -30 100 -220";
  case ')':
    return "M 0 760 Q 100 570 100 270 Q 100 -30 0 -220";
  case '*':
    return "M 50 730 L 50 350 M 0 630 L 100 450 M 0 450 L 100 630";
  case '+':
    return "M 0 290 L 100 290 M 50 530 L 50 50";
  case ',':
    return "M 60 45 Q 65 -60 15 -120";
  case '-':
    return "M 0 260 L 100 260";
  case '.':
    return "M 50 25 L 50 30";
  case '/':
    return "M 0 -150 L 100 750";
  case ':':
    return "M 50 25 L 50 30 M 50 450 L 50 455";
  case ';':
    return "M 50 450 L 50 455 M 60 45 Q 65 -60 15 -120";
  case '<':
    return "M 100 540 L 0 290 L 100 40";
  case '=':
    return "M 0 170 L 100 170 M 0 410 L 100 410";
  case '>':
    return "M 0 540 L 100 290 L 0 40";
  case '?':
    return "M 0 550 Q 0 710 50 710 Q 100 710 100 550 Q 100 470 65 375 Q 50 330 50 200 M 50 25 L 50 30";
  case '@':
    return "M 85 100 Q 65 -20 38 -20 Q 0 -20 0 330 Q 0 740 50 740 Q 100 740 100 400 Q 100 140 74 140 Q 60 140 67 400 L "
           "72 520 M 68 450 Q 60 540 45 540 Q 25 540 25 320 Q 25 140 43 140 Q 57 140 65 270";
  case '[':
    return "M 100 760 L 0 760 L 0 -200 L 100 -200";
  case '\\':
    return "M 0 750 L 100 -150";
  case ']':
    return "M 0 760 L 100 760 L 100 -200 L 0 -200";
  case '^':
    return "M 0 380 L 50 700 L 100 380";
  case '_':
    return "M 0 -120 L 100 -120";
  case '`':
    return "M 15 730 L 80 550";
  case '{':
    return "M 100 760 Q 38 760 38 585 L 38 415 Q 38 280 0 280 Q 38 280 38 145 L 38 -25 Q 38 -200 100 -200";
  case '|':
    return "M 50 760 L 50 -200";
  case '}':
    return "M 0 760 Q 62 760 62 585 L 62 415 Q 62 280 100 280 Q 62 280 62 145 L 62 -25 Q 62 -200 0 -200";
  case '~':
    return "M 0 230 Q 25 420 50 280 Q 75 140 100 330";
  default:
    return {};
  }
}
} // namespace reader_pdf::detail
