#include "NozzleValues.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "libslic3r/PrintConfig.hpp"

namespace Slic3r { namespace GUI {

bool differs_between_nozzles(const DynamicPrintConfig& config, const char* key)
{
    const auto* values = dynamic_cast<const ConfigOptionVectorBase*>(config.option(key));
    if (values == nullptr)
        return false;
    const std::vector<std::string> texts = values->vserialize();
    return std::adjacent_find(texts.begin(), texts.end(), std::not_equal_to<>()) != texts.end();
}

void use_for_every_nozzle(DynamicPrintConfig& config, const char* key, size_t nozzle)
{
    auto* values = dynamic_cast<ConfigOptionVectorBase*>(config.option(key));
    if (values == nullptr || nozzle >= values->size())
        return;
    const std::unique_ptr<ConfigOption> source(values->clone());
    for (size_t i = 0; i < values->size(); ++i)
        values->set_at(source.get(), i, nozzle);
}

bool set_nozzle_value(DynamicPrintConfig& config, const char* key, size_t nozzle, double value)
{
    auto*                  values  = dynamic_cast<ConfigOptionVector<double>*>(config.option(key));
    const ConfigOptionDef* allowed = config.def() != nullptr ? config.def()->get(key) : nullptr;
    if (values == nullptr || allowed == nullptr || nozzle >= values->values.size() || !std::isfinite(value) || value < allowed->min || value > allowed->max)
        return false;
    values->values[nozzle] = value;
    return true;
}

}} // namespace Slic3r::GUI
