#pragma once

// Finds loose strands in a camera picture with Obico's failure detection model
// (https://github.com/TheSpaghettiDetective/obico-server, AGPL-3.0), made four times smaller by storing its
// weights in 8 bits. Everything runs on this PC, no picture leaves it.

#include "Picture.hpp"

#include <memory>
#include <string>
#include <vector>

namespace Slic3r::Fleet {

// Corners from 0 to 1 across the picture.
struct Strand
{
    double left = 0, top = 0, right = 0, bottom = 0;
    double confidence = 0;
};

class StrandFinder
{
public:
    virtual ~StrandFinder() = default;
    virtual bool find(const Picture& picture, std::vector<Strand>& strands, std::string& error) = 0;
};

// Takes some 100 MB, so it only exists while something is printing. Use it from one thread at a time.
class SpaghettiDetector : public StrandFinder
{
public:
    // Null with `error` filled in when the files in `folder` (resources/spaghetti) can't be used.
    static std::unique_ptr<SpaghettiDetector> load(const std::string& folder, std::string& error);
    ~SpaghettiDetector() override;

    bool find(const Picture& picture, std::vector<Strand>& strands, std::string& error) override;

private:
    struct Runtime;
    explicit SpaghettiDetector(std::unique_ptr<Runtime> runtime);

    std::unique_ptr<Runtime> m_runtime;
};

// The model sees a picture 416 pixels wide, and a small tangle in the K2's 1280 is nothing but a smudge there. So the
// bed gets a closer look as well: the whole picture first, then squares over its lower three quarters. The boxes are
// those of the whole picture and one strand is in the list once.
bool find_closely(StrandFinder& finder, const Picture& picture, std::vector<Strand>& strands, std::string& error);

struct Window
{
    int x = 0, y = 0, width = 0, height = 0;
};

// Parts of it that can be tested without the model.
std::vector<Window> windows_of(int width, int height);
Picture             cut_out(const Picture& picture, const Window& window);
std::vector<float>  model_input(const Picture& picture, int side);
std::vector<Strand> without_overlaps(std::vector<Strand> strands);
double              total_confidence(const std::vector<Strand>& strands);

} // namespace Slic3r::Fleet
