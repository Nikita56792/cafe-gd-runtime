#pragma once

#include "node.h"
#include "../content/layout_loader.h"

// Prepared connections are scoped to one scene instance. Resolve every endpoint
// before attaching any callback so an invalid record cannot partly wire a scene.
class SceneSignalBindings {
public:
    using EmitterResolver = std::function<GodotSignal*(const std::string&, const std::string&)>;
    using NodeResolver = std::function<Node*(const std::string&)>;
    using ErrorHandler = std::function<void(const std::string&)>;

    void clear() { lifetime_.reset(); }

    bool bind(const std::vector<content::LayoutSignalConnection>& connections,
              const EmitterResolver& resolveEmitter, const NodeResolver& resolveReceiver,
              const ErrorHandler& report) {
        struct Prepared {
            GodotSignal* emitter;
            Node* receiver;
            const content::LayoutSignalConnection* data;
            Node::ScriptMethod method;
        };
        std::vector<Prepared> prepared;
        for (const auto& connection : connections) {
            const std::string location = connection.sourcePath + ':' + connection.signal +
                                         " -> " + connection.targetPath + ':' + connection.method;
            GodotSignal* emitter = resolveEmitter(connection.sourcePath, connection.signal);
            Node* receiver = resolveReceiver(connection.targetPath);
            if (!emitter || !receiver || connection.unbindArguments > connection.emittedArguments) {
                if (report) report(location + ": missing endpoint or invalid argument count");
                return false;
            }
            const auto arity = connection.emittedArguments - connection.unbindArguments +
                               connection.boundArguments.size();
            auto method = receiver->resolveScriptMethod(connection.method, arity);
            if (!method) {
                if (report) report(location + ": method or argument count unavailable");
                return false;
            }
            prepared.push_back({emitter, receiver, &connection, std::move(method)});
        }

        clear();
        if (prepared.empty()) return true;
        lifetime_ = std::make_shared<int>(0);
        runtime_owner::Guard connectionOwner(lifetime_);
        for (const auto& entry : prepared) {
            const auto& connection = *entry.data;
            auto callback = [
                receiver = runtime_owner::Context{entry.receiver->lifetime, true},
                method = entry.method, connection, report
            ](std::span<const Variant> args) {
                if (!receiver.alive()) return;
                const auto location = connection.sourcePath + ':' + connection.signal;
                if (args.size() != connection.emittedArguments) {
                    if (report) report(location + ": unexpected signal arity");
                    return;
                }
                runtime_owner::Guard receiverOwner(receiver);
                auto keptArgs = args.first(args.size() - connection.unbindArguments);
                if (connection.boundArguments.empty()) {
                    if (!method(keptArgs) && report) report(location + ": invalid signal argument type");
                    return;
                }
                std::vector<Variant> callArgs(keptArgs.begin(), keptArgs.end());
                for (const auto& value : connection.boundArguments) {
                    std::visit([&](const auto& item) { callArgs.emplace_back(item); }, value);
                }
                if (!method(callArgs) && report) report(location + ": invalid signal argument type");
            };
            if (connection.deferred) entry.emitter->connectDeferred(std::move(callback), connection.once);
            else if (connection.once) entry.emitter->connectOnce(std::move(callback));
            else entry.emitter->connect(std::move(callback));
        }
        return true;
    }

private:
    std::shared_ptr<int> lifetime_;
};
