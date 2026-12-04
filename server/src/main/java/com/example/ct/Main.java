package com.example.ct;

import java.nio.file.Path;
import java.nio.file.Paths;

/**
 * Entry point:
 *   java com.example.ct.Main [port] [data-file] [static-dir]
 * Defaults to 127.0.0.1:8080 with data under ./data/app-state.json and
 * static files under ./web.
 */
public final class Main {

    public static void main(String[] args) throws Exception {
        int port = args.length > 0 ? Integer.parseInt(args[0]) : 8080;
        Path dataFile = args.length > 1 ? Paths.get(args[1]) : Paths.get("data", "app-state.json");
        Path staticDir = args.length > 2 ? Paths.get(args[2]) : Paths.get("web");

        Store store = new Store(dataFile);
        AppService service = new AppService(store);
        if (store.state().components.isEmpty()) {
            service.seedDemo();
        }

        WebServer web = new WebServer(service, staticDir);
        web.start(port);
        System.out.println("Component tree editor running at http://127.0.0.1:" + web.port());
        System.out.println("State file: " + dataFile.toAbsolutePath());

        Runtime.getRuntime().addShutdownHook(new Thread(web::stop));
        Thread.currentThread().join();
    }
}
