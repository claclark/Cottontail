#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "meadowlark/meadowlark.h"

namespace {
struct Samples {
  const char *tag;
  std::vector<const char *> records;
};

// One night at a small observatory, as recorded by three departments.
const Samples samples[] = {
    {"#sky", {
        R"({"target":"Moon","instrument":"binoculars","seeing":4,"note":"Crater rims sharp along the terminator."})",
        R"({"target":"Jupiter","instrument":"reflector","seeing":3,"note":"Three moons west, one east."})",
        R"({"target":"Pleiades","instrument":"naked eye","seeing":4,"note":"Six stars certain. Seventh disputed."})",
        R"({"target":"Orion Nebula","instrument":"reflector","seeing":2,"note":"Cloud crossed the field halfway through the sketch."})",
        R"({"target":"Venus","instrument":"binoculars","seeing":1,"note":"First sighting through the kitchen window at dawn."})",
    }},
    {"#lost", {
        R"({"item":"one mitten","found":"south dome","claimed":false})",
        R"({"item":"thermos","found":"eyepiece cabinet","claimed":true,"contents":"tomato soup"})",
        R"({"item":"star chart","found":"kitchen","claimed":false,"inscription":"Other way up, Ted."})",
        R"({"item":"step stool","found":"roof","claimed":true})",
        R"({"item":"brass key","found":"biscuit tin","claimed":false,"opens":"biscuit tin"})",
        R"({"item":"second mitten","found":"south dome","claimed":false,"note":"Also left-handed."})",
    }},
    {"#handover", {
        R"({"time":"20:10","crew":["Mina","Ted"],"entry":"South dome shutter sticks at the halfway mark."})",
        R"({"time":"21:05","crew":["Ted"],"entry":"Moved the step stool to the roof to inspect the shutter."})",
        R"({"time":"22:30","crew":["Jo"],"entry":"Found the red flashlight. It was on, in the red flashlight drawer."})",
        R"({"time":"00:15","crew":["Mina"],"entry":"Jupiter sketch filed under the date the shift began."})",
        R"({"time":"02:40","crew":["Jo","Ted"],"entry":"Clouded over. Replaced the south dome shutter roller."})",
        R"({"time":"04:20","crew":["Ted"],"entry":"Shutter now opens all the way. Step stool accounted for."})",
        R"({"time":"06:05","crew":["Mina","Jo"],"entry":"Closed both domes. Left soup for the day crew."})",
    }},
};
} // namespace

int main(int argc, char **argv) {
  std::string meadow;
  if (argc == 3 && std::string_view(argv[1]) == "--meadow") {
    meadow = argv[2];
  } else if (argc != 1) {
    std::cerr << "usage: " << argv[0] << " [--meadow meadow]\n";
    return argc == 2 && std::string_view(argv[1]) == "--help" ? 0 : 1;
  }

  std::string error;
  auto warren = cottontail::meadowlark::open_meadow(meadow, &error);
  if (warren == nullptr) {
    std::cerr << argv[0] << ": " << error << "\n";
    return 1;
  }
  for (const auto &group : samples) {
    for (const char *record : group.records) {
      if (!cottontail::meadowlark::tag(warren, group.tag, record, &error)) {
        std::cerr << argv[0] << ": " << group.tag << ": " << error << "\n";
        return 1;
      }
    }
    std::cout << group.tag << " appended " << group.records.size() << " records\n";
  }
  return 0;
}
