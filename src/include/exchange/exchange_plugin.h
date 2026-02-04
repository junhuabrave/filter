#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include "exchange/exchange_session.h"
#include "protocol/protocol_parser.h"

namespace mdh {

// Plugin metadata
struct ExchangePluginInfo {
    std::string name;
    std::string version;
    ExchangeId exchangeId;
    std::string description;
};

// Abstract plugin interface - implement this for each exchange
class IExchangePlugin {
public:
    virtual ~IExchangePlugin() = default;
    
    // Plugin info
    virtual const ExchangePluginInfo& getInfo() const = 0;
    
    // Factory methods
    virtual std::unique_ptr<IExchangeSession> createSession() = 0;
    virtual std::unique_ptr<IProtocolParser> createParser() = 0;
    
    // Protocol-specific configuration
    virtual void loadConfig(const std::string& configPath) = 0;
};

// Plugin registry - singleton
class ExchangePluginRegistry {
public:
    static ExchangePluginRegistry& instance() {
        static ExchangePluginRegistry registry;
        return registry;
    }
    
    void registerPlugin(std::unique_ptr<IExchangePlugin> plugin) {
        auto id = plugin->getInfo().exchangeId;
        plugins_[id] = std::move(plugin);
    }
    
    IExchangePlugin* getPlugin(ExchangeId id) {
        auto it = plugins_.find(id);
        return it != plugins_.end() ? it->second.get() : nullptr;
    }
    
    template<typename F>
    void forEachPlugin(F&& func) {
        for (auto& [id, plugin] : plugins_) {
            func(*plugin);
        }
    }

private:
    ExchangePluginRegistry() = default;
    std::unordered_map<ExchangeId, std::unique_ptr<IExchangePlugin>> plugins_;
};

// Macro for plugin registration
#define REGISTER_EXCHANGE_PLUGIN(PluginClass) \
    namespace { \
        struct PluginClass##Registrar { \
            PluginClass##Registrar() { \
                ExchangePluginRegistry::instance().registerPlugin( \
                    std::make_unique<PluginClass>()); \
            } \
        }; \
        static PluginClass##Registrar _##PluginClass##_registrar; \
    }

}  // namespace mdh
