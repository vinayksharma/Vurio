/*
 * File: core/server.cpp
 * Purpose: Implements the main server application (MediaDedupServer).
 * Summary:
 *   - Parses CLI options, initializes configuration and subsystems
 *   - Starts the gRPC server and orchestrated services (DB, TPM, scheduler)
 *   - Subscribes to console events and handles graceful shutdown
 * Usage:
 *   - Linked into the media_dedup_server executable (see CMakeLists.txt)
 *   - Constructed by Poco::Util::ServerApplication runtime in main
 */
#include "core/server.hpp"
#include "core/logging_setup.hpp"
#include "core/instance_checker.hpp"
#include "core/instance_paths.hpp"
#include "core/config_manager.hpp"
#include "generated/version_info.hpp"
#include <Poco/UUIDGenerator.h>
#include <unistd.h>
#include "config/config_manager_factory.hpp"
#include "core/server_initializer.hpp"
#include "catalogue/catalogue_manager.hpp"
#include "core/process_restart.hpp"
#include "core/server_shutdown.hpp"
#include "core/console_input_manager.hpp"
#include "utils/orphan_sweeper.hpp"
#include <Poco/Logger.h>
#include <Poco/Util/HelpFormatter.h>
#include <iostream>
#include <thread>
#include <chrono>
#include <cstdlib>
#include <filesystem>

namespace MediaDedup
{
    MediaDedupServer::MediaDedupServer()
        : logger_(Poco::Logger::get("MediaDedupServer")),
          console_input_manager_(::MediaDedupServer::Core::ConsoleInputManager::getInstance()),
          console_subscription_id_(0),
          help_requested_(false),
          daemon_mode_(false)
    {
    }

    void MediaDedupServer::initialize(Application &self)
    {
        logger_.information("Initializing Media Deduplication Server");
    }

    void MediaDedupServer::uninitialize()
    {
        // Avoid logging here to prevent races with logging subsystem teardown
    }

    void MediaDedupServer::defineOptions(Poco::Util::OptionSet &options)
    {
        Poco::Util::ServerApplication::defineOptions(options);

        // Basic help option
        options.addOption(
            Poco::Util::Option("help", "h", "Display help information")
                .required(false)
                .repeatable(false)
                .callback(Poco::Util::OptionCallback<MediaDedupServer>(this, &MediaDedupServer::handleHelp)));

        options.addOption(
            Poco::Util::Option("config", "c", "Load configuration file")
                .required(false)
                .repeatable(false)
                .argument("file")
                .callback(Poco::Util::OptionCallback<MediaDedupServer>(this, &MediaDedupServer::handleConfig)));

        options.addOption(
            Poco::Util::Option("catalogue", "", "Open this catalogue (name, id or folder) instead of the last one used")
                .required(false)
                .repeatable(false)
                .argument("catalogue")
                .callback(Poco::Util::OptionCallback<MediaDedupServer>(this, &MediaDedupServer::handleCatalogue)));

        options.addOption(
            Poco::Util::Option("debug", "d", "Enable debug mode")
                .required(false)
                .repeatable(false)
                .callback(Poco::Util::OptionCallback<MediaDedupServer>(this, &MediaDedupServer::handleDebug)));
    }

    void MediaDedupServer::handleOption(const std::string &name, const std::string &value)
    {
        Poco::Util::ServerApplication::handleOption(name, value);
    }

    void MediaDedupServer::handleHelp(const std::string &name, const std::string &value)
    {
        help_requested_ = true;
        Poco::Util::HelpFormatter helpFormatter(options());
        helpFormatter.setCommand(commandName());
        helpFormatter.setUsage("OPTIONS");
        helpFormatter.setHeader("Media Deduplication Server");
        helpFormatter.format(std::cout);
        stopOptionsProcessing();
    }

    void MediaDedupServer::handleConfig(const std::string &name, const std::string &value)
    {
        config_file_ = value;
    }

    void MediaDedupServer::handleCatalogue(const std::string &name, const std::string &value)
    {
        requested_catalogue_ = value;
    }

    void MediaDedupServer::handleDebug(const std::string &name, const std::string &value)
    {
        // For now, this is just parsed to avoid exception.
    }

    int MediaDedupServer::main(const std::vector<std::string> &args)
    {
        // Set up color-coded logging with timestamps and log levels
        LoggingSetup logging_setup;
        logging_setup.setupColorLogging();

        // Set initial log level (will be updated after config is loaded)
        Poco::Logger::root().setLevel(Poco::Message::PRIO_INFORMATION);

        logger_.information("Media Deduplication Server starting...");

        if (help_requested_)
        {
            return Application::EXIT_OK;
        }

        try
        {
            // Resolve config path: use user-provided path, or CWD-relative first, then try project-relative
            std::string config_path = "config/config.yaml";
            if (!config_file_.empty()) {
                config_path = config_file_;
            } else if (!std::filesystem::exists(config_path) && std::filesystem::exists("dedup_server/config/config.yaml")) {
                config_path = "dedup_server/config/config.yaml";
            }
            logger_.information("Using config file: " + config_path);
            config_manager_ = ConfigManagerFactory::createForProduction(config_path, true);
            ServerInitializer initializer(config_manager_);

            if (!initializer.initializeConfiguration())
            {
                logger_.error("Failed to initialize configuration");
                return Application::EXIT_CONFIG;
            }

            // Check for existing instances after configuration is loaded
            InstanceChecker instance_checker(config_manager_);
            if (!instance_checker.checkForExistingInstances())
            {
                logger_.error("Another instance of Media Deduplication Server is already running. Exiting.");
                return Application::EXIT_TEMPFAIL;
            }

            // We are the only instance, so any surviving media subprocess is
            // an orphan of a previous run that died mid-processing. run.sh
            // sweeps these too, but launches that bypass the scripts (Swift
            // UI, direct binary runs) need the binary to sweep for itself.
            sweepOrphanedMediaSubprocesses();

            // Initialize database (CAT-1: of the catalogue asked for on the
            // command line or in VURIO_CATALOGUE, else the last one used).
            if (requested_catalogue_.empty())
                if (const char *env = std::getenv("VURIO_CATALOGUE"))
                    requested_catalogue_ = env;
            initializer.setRequestedCatalogue(requested_catalogue_);
            if (!initializer.initializeDatabase())
            {
                logger_.error("Failed to initialize database");
                return Application::EXIT_CONFIG;
            }

            // Initialize console input manager
            if (!console_input_manager_.initialize())
            {
                logger_.error("Failed to initialize console input manager");
                return Application::EXIT_CONFIG;
            }

            // Initialize TPM
            if (!initializer.initializeTPM())
            {
                logger_.error("Failed to initialize TPM");
                return Application::EXIT_CONFIG;
            }

            // Initialize SchedulerService and FilesManager
            if (!initializer.initializeSchedulerAndFiles())
            {
                logger_.error("Failed to initialize scheduler and files");
                return Application::EXIT_CONFIG;
            }


            // Setup configuration change callback
            initializer.setupConfigChangeCallback([this, &initializer](const std::string &file_path)
                                                  {
                try {
                    // Handle configuration changes
                    std::string new_log_level = config_manager_->getPropertyValue<std::string>("logging.level", logging_level_);
                    int new_acquire_timeout = config_manager_->getPropertyValue<int>("database.session.acquireTimeoutMs", 3000);
                    std::string new_mode = config_manager_->getPropertyValue<std::string>("server.mode", server_mode_);

                    if (new_log_level != logging_level_)
                    {
                        // Log the change before applying the new level to ensure it's visible
                        logger_.information("Logging level changed: " + logging_level_ + " -> " + new_log_level);
                        logging_level_ = new_log_level;
                        LoggingSetup logging_setup;
                        logging_setup.applyLogLevel(logging_level_);
                        // Log confirmation after applying the new level
                        logger_.information("Logging level successfully updated to: " + new_log_level);
                    }

                    // Apply DB session timings live (DB-4: backoff is gone —
                    // waiters block on a condition variable, nothing to tune)
                    if (database_manager_)
                    {
                        database_manager_->setSessionAcquireTimeoutMs(new_acquire_timeout);
                    }

                    if (new_mode != server_mode_)
                    {
                        logger_.information("Server mode changed: " + server_mode_ + " -> " + new_mode);
                        server_mode_ = new_mode;
                    }
                } catch (const std::exception &e) {
                    logger_.warning(std::string("Failed to handle file change: ") + e.what());
                } });

            // Subscribe to console events
            console_subscription_id_ = console_input_manager_.subscribeToConsoleEvents(
                [this](const ::MediaDedupServer::Core::ConsoleEvent &event)
                {
                    handleConsoleEvent(event);
                });

            // Get initialized components
            database_manager_ = std::move(initializer.getDatabaseManager());
            tpm_ = initializer.getTPM();
            scheduler_service_ = initializer.getSchedulerService();
            files_manager_ = initializer.getFilesManager();
            media_processor_ = initializer.getMediaProcessor();

            // BROKER-1: the API lives on a per-instance socket, and the
            // instance announces itself to the broker so a UI of the same
            // build can find it. Once its UI leaves, the instance shuts down
            // the same way the scheduler's failure path does.
            ::MediaDedup::Core::InstancePaths::pruneStale();
            const std::string instance_dir = ::MediaDedup::Core::InstancePaths::forPid(getpid()).string();
            if (instance_dir.empty())
            {
                logger_.error("HOME not set; cannot create the instance directory for the gRPC socket");
                return Application::EXIT_CONFIG;
            }
            logger_.information("Starting gRPC Server in " + instance_dir + "...");
            grpc_server_ = std::make_unique<::MediaDedup::Core::GrpcServerCore>();
            grpc_server_->start(
                instance_dir, config_manager_, database_manager_, files_manager_, tpm_,
                initializer.getThumbnailCache(), initializer.getTranscodingCache(),
                initializer.getDuplicateFinder(), scheduler_service_,
                [this](bool paired)
                {
                    if (instance_broker_) instance_broker_->setBusy(paired);
                },
                [this]()
                {
                    logger_.information("Paired client is gone; shutting this instance down");
                    console_input_manager_.stop();
                });

            {
                ::MediaDedup::Core::InstanceDescriptor self;
                self.instance_id = Poco::UUIDGenerator::defaultGenerator().createRandom().toString();
                self.endpoint = grpc_server_->endpoint();
                self.cookie_path = grpc_server_->cookiePath();
                self.version = VersionInfo::kVersion;
                self.commit = VersionInfo::kCommit;
                self.branch = VersionInfo::kBranch;
                self.dirty = VersionInfo::kDirty;
                self.pid = static_cast<std::int64_t>(getpid());
                if (const char *group = std::getenv("VURIO_INSTANCE_GROUP"))
                {
                    self.launch_group = group;
                }
                int broker_port = config_manager_->getPropertyValue<int>(
                    "server.broker.port", ::MediaDedup::Core::InstanceBroker::kDefaultPort);
                instance_broker_ = std::make_unique<::MediaDedup::Core::InstanceBroker>(self, broker_port);
                instance_broker_->start();
            }

            // Set shutdown callback for scheduler service
            if (scheduler_service_)
            {
                scheduler_service_->setShutdownCallback([this]()
                                                        {
                    Poco::Logger &logger = Poco::Logger::get("MediaDedupServer");
                    logger.error("Scheduler service triggered server shutdown due to job failures");
                    console_input_manager_.stop(); });
            }

            // Initialize server variables for logging
            database_path_ = Catalogue::Manager::instance().paths().database().string();
            logging_level_ = config_manager_->getPropertyValue<std::string>("logging.level", "info");
            server_mode_ = "EMBEDDING"; // Single mode operation

            // Apply the logging level from configuration
            LoggingSetup logging_setup;
            logging_setup.applyLogLevel(logging_level_);

            // Start console input processing AFTER configuration is loaded
            console_input_manager_.start();

            // CAT-2: a catalogue switch leaves through the same door as a quit.
            ::MediaDedup::Core::ProcessRestart::setTrigger([this]()
                                                           {
                logger_.information("Restarting on another catalogue");
                console_input_manager_.stop(); });

            // Log startup information
            logStartupInfo();

            // Wait for shutdown signal
            try
            {
                logger_.debug("Waiting for shutdown signal...");
                waitForShutdown();
                logger_.debug("Shutdown signal received");
            }
            catch (const std::exception &e)
            {
                logger_.error("Exception while waiting for shutdown: %s", e.what());
            }
            catch (...)
            {
                logger_.error("Unknown exception while waiting for shutdown");
            }

            // Handle shutdown gracefully
            try
            {
                logger_.debug("Starting graceful shutdown sequence...");
                ServerShutdown shutdown_handler(config_manager_);
                shutdown_handler.handleShutdown(
                    database_manager_,
                    tpm_,
                    scheduler_service_,
                    files_manager_,
                    media_processor_,
                    console_input_manager_,
                    console_subscription_id_);
                logger_.debug("Graceful shutdown completed successfully");
            }
            catch (const std::exception &e)
            {
                logger_.error("Exception during graceful shutdown: %s", e.what());
            }
            catch (...)
            {
                logger_.error("Unknown exception during graceful shutdown");
            }

            // Leave the broker first so nobody is handed this endpoint while
            // it is closing.
            if (instance_broker_) {
                instance_broker_->stop();
                instance_broker_.reset();
            }
            // Ensure services are destroyed before application uninitialization / static teardown
            if (grpc_server_) {
                grpc_server_->stop();
                grpc_server_.reset();
            }
            scheduler_service_.reset();
            files_manager_.reset();
            media_processor_.reset();
            tpm_.reset();
            database_manager_.reset();
            // CAT-1: the catalogue's lock goes last, after its database.
            Catalogue::Manager::instance().shutdown();

            // CAT-2: start again on the catalogue now chosen.
            if (::MediaDedup::Core::ProcessRestart::requested())
            {
                ::MediaDedup::Core::ProcessRestart::execNow();
                logger_.error("Could not restart the server; exiting instead");
            }

            // Hard-exit to bypass global/static destructors in third-party libs that may abort
            std::_Exit(Application::EXIT_OK);
        }
        catch (const std::exception &e)
        {
            logger_.error("Server error: %s", e.what());
            return Application::EXIT_SOFTWARE;
        }
    }

    void MediaDedupServer::waitForShutdown()
    {
        try
        {
            logger_.debug("Waiting for console input manager to finish...");
            // Wait for console input manager to finish
            console_input_manager_.waitForShutdown();
            logger_.debug("Console input manager finished");
        }
        catch (const std::exception &e)
        {
            logger_.error("Exception while waiting for console input manager: %s", e.what());
        }
        catch (...)
        {
            logger_.error("Unknown exception while waiting for console input manager");
        }
    }

    void MediaDedupServer::handleConsoleEvent(const ::MediaDedupServer::Core::ConsoleEvent &event)
    {
        using namespace ::MediaDedupServer::Core;

        try
        {
            switch (event.type)
            {
            case ConsoleEventType::SIGNAL_INTERRUPT:
            case ConsoleEventType::SIGNAL_TERMINATE:
            case ConsoleEventType::SIGNAL_QUIT:
                logger_.information("Received shutdown signal: {}", event.command);
                // Stop the console input manager to trigger shutdown
                try
                {
                    console_input_manager_.stop();
                    logger_.debug("Console input manager stopped successfully");
                }
                catch (const std::exception &e)
                {
                    logger_.error("Exception stopping console input manager: %s", e.what());
                }
                catch (...)
                {
                    logger_.error("Unknown exception stopping console input manager");
                }
                break;

            case ConsoleEventType::COMMAND_EXIT:
            case ConsoleEventType::COMMAND_QUIT:
            case ConsoleEventType::COMMAND_SHUTDOWN:
                logger_.information("Received shutdown command: {}", event.command);
                // Stop the console input manager to trigger shutdown
                try
                {
                    console_input_manager_.stop();
                    logger_.debug("Console input manager stopped successfully");
                }
                catch (const std::exception &e)
                {
                    logger_.error("Exception stopping console input manager: %s", e.what());
                }
                catch (...)
                {
                    logger_.error("Unknown exception stopping console input manager");
                }
                break;

            case ConsoleEventType::COMMAND_RESTART:
                // AR-3: the legacy HTTP server is gone; nothing to restart
                // in-process (the launcher restarts the whole server).
                logger_.information("Restart command is a no-op (legacy web server removed in AR-3)");
                break;

            case ConsoleEventType::COMMAND_STATUS:
                logger_.information("Server status requested");
                logStartupInfo();
                break;

            case ConsoleEventType::COMMAND_HELP:
                logger_.information("Available commands:");
                logger_.information("  exit, quit, shutdown - Stop the server");
                logger_.information("  status - Show server status");
                logger_.information("  help - Show this help message");
                break;

            case ConsoleEventType::UNKNOWN_COMMAND:
                logger_.warning("Unknown command: {}", event.command);
                logger_.information("Type 'help' for available commands");
                break;
            }
        }
        catch (const std::exception &e)
        {
            logger_.error("Exception in console event handler: %s", e.what());
        }
        catch (...)
        {
            logger_.error("Unknown exception in console event handler");
        }
    }

    void MediaDedupServer::logStartupInfo()
    {
        logger_.information("=== Media Deduplication Server Started ===");
        logger_.information("Configuration file: " + config_manager_->getConfigFilePath());
        logger_.information("Database path: " + database_path_);
        logger_.information("API: gRPC over " + (grpc_server_ ? grpc_server_->endpoint() : std::string("<not started>")));
        if (instance_broker_)
        {
            logger_.information(std::string("Discovery: ") +
                                (instance_broker_->isBroker() ? "hosting the broker" : "registered with the broker") +
                                " on 127.0.0.1:" + std::to_string(instance_broker_->port()));
        }
        logger_.information("==========================================");
        logger_.information("Server running. Press Ctrl+C to stop or type 'exit' to quit...");
    }

    void MediaDedupServer::logShutdownInfo()
    {
        logger_.information("=== Media Deduplication Server Shutdown ===");
        logger_.information("Server has been stopped gracefully");
    }

    MediaDedupServer::~MediaDedupServer()
    {
        // Destructor implementation - can be extended if needed
    }

} // namespace MediaDedup
