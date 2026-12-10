
        #[test]
        fn wenyan() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/wenyan.wy"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/wenyan.wy"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just wenyan, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/wenyan.wy").unwrap();

            println!("{} ./tests/data/wenyan.wy", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn gwion() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/gwion.gw"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/gwion.gw"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just gwion, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/gwion.gw").unwrap();

            println!("{} ./tests/data/gwion.gw", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn cogent() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/cogent.cogent"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/cogent.cogent"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just cogent, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/cogent.cogent").unwrap();

            println!("{} ./tests/data/cogent.cogent", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn renpy() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/renpy.rpy"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/renpy.rpy"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just renpy, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/renpy.rpy").unwrap();

            println!("{} ./tests/data/renpy.rpy", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn racket() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/racket.rkt"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/racket.rkt"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just racket, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/racket.rkt").unwrap();

            println!("{} ./tests/data/racket.rkt", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn clojurec() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/clojurec.cljc"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/clojurec.cljc"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just clojurec, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/clojurec.cljc").unwrap();

            println!("{} ./tests/data/clojurec.cljc", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn postcss() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/postcss.sss"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/postcss.sss"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just postcss, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/postcss.sss").unwrap();

            println!("{} ./tests/data/postcss.sss", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn dhall() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/dhall.dhall"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/dhall.dhall"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just dhall, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/dhall.dhall").unwrap();

            println!("{} ./tests/data/dhall.dhall", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn open_policy_agent() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/open_policy_agent.rego"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/open_policy_agent.rego"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just open_policy_agent, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/open_policy_agent.rego").unwrap();

            println!("{} ./tests/data/open_policy_agent.rego", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn glimmer_js() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/glimmer_js.gjs"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/glimmer_js.gjs"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just glimmer_js, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/glimmer_js.gjs").unwrap();

            println!("{} ./tests/data/glimmer_js.gjs", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn urweb_urs() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/urweb_urs.urs"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/urweb_urs.urs"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just urweb_urs, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/urweb_urs.urs").unwrap();

            println!("{} ./tests/data/urweb_urs.urs", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn plantuml() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/plantuml.puml"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/plantuml.puml"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just plantuml, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/plantuml.puml").unwrap();

            println!("{} ./tests/data/plantuml.puml", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn ron() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/ron.ron"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/ron.ron"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just ron, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/ron.ron").unwrap();

            println!("{} ./tests/data/ron.ron", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn pyret() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/pyret.arr"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/pyret.arr"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just pyret, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/pyret.arr").unwrap();

            println!("{} ./tests/data/pyret.arr", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn pest() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/pest.pest"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/pest.pest"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just pest, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/pest.pest").unwrap();

            println!("{} ./tests/data/pest.pest", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn jslt() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/jslt.jslt"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/jslt.jslt"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just jslt, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/jslt.jslt").unwrap();

            println!("{} ./tests/data/jslt.jslt", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn blade_blade() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/blade.blade.php"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/blade.blade.php"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just blade_blade, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/blade.blade.php").unwrap();

            println!("{} ./tests/data/blade.blade.php", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn linguafranca() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/linguafranca.lf"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/linguafranca.lf"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just linguafranca, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/linguafranca.lf").unwrap();

            println!("{} ./tests/data/linguafranca.lf", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn nuget() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/NuGet.Config"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/NuGet.Config"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just nuget, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/NuGet.Config").unwrap();

            println!("{} ./tests/data/NuGet.Config", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn abnf() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/abnf.abnf"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/abnf.abnf"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just abnf, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/abnf.abnf").unwrap();

            println!("{} ./tests/data/abnf.abnf", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn c() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/c.c"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/c.c"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just c, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/c.c").unwrap();

            println!("{} ./tests/data/c.c", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn clojurescript() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/clojurescript.cljs"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/clojurescript.cljs"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just clojurescript, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/clojurescript.cljs").unwrap();

            println!("{} ./tests/data/clojurescript.cljs", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn hicad() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/hicad.mac"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/hicad.mac"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just hicad, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/hicad.mac").unwrap();

            println!("{} ./tests/data/hicad.mac", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn brightscript() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/brightscript.brs"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/brightscript.brs"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just brightscript, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/brightscript.brs").unwrap();

            println!("{} ./tests/data/brightscript.brs", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn xtend() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/xtend.xtend"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/xtend.xtend"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just xtend, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/xtend.xtend").unwrap();

            println!("{} ./tests/data/xtend.xtend", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn gml() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/gml.gml"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/gml.gml"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just gml, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/gml.gml").unwrap();

            println!("{} ./tests/data/gml.gml", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn nextflow() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/nextflow.nf"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/nextflow.nf"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just nextflow, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/nextflow.nf").unwrap();

            println!("{} ./tests/data/nextflow.nf", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn dreammaker() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/dreammaker.dm"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/dreammaker.dm"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just dreammaker, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/dreammaker.dm").unwrap();

            println!("{} ./tests/data/dreammaker.dm", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn chapel() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/chapel.chpl"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/chapel.chpl"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just chapel, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/chapel.chpl").unwrap();

            println!("{} ./tests/data/chapel.chpl", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn factor() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/factor.factor"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/factor.factor"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just factor, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/factor.factor").unwrap();

            println!("{} ./tests/data/factor.factor", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn swig() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/swig.i"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/swig.i"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just swig, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/swig.i").unwrap();

            println!("{} ./tests/data/swig.i", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn typst() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/typst.typ"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/typst.typ"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just typst, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/typst.typ").unwrap();

            println!("{} ./tests/data/typst.typ", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn pan() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/pan.pan"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/pan.pan"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just pan, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/pan.pan").unwrap();

            println!("{} ./tests/data/pan.pan", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn rpmspec() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/rpmspec.spec"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/rpmspec.spec"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just rpmspec, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/rpmspec.spec").unwrap();

            println!("{} ./tests/data/rpmspec.spec", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn emacs_lisp() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/emacs_lisp.el"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/emacs_lisp.el"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just emacs_lisp, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/emacs_lisp.el").unwrap();

            println!("{} ./tests/data/emacs_lisp.el", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn c3() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/c3.c3"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/c3.c3"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just c3, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/c3.c3").unwrap();

            println!("{} ./tests/data/c3.c3", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn alloy() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/alloy.als"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/alloy.als"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just alloy, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/alloy.als").unwrap();

            println!("{} ./tests/data/alloy.als", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn clojure() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/clojure.clj"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/clojure.clj"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just clojure, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/clojure.clj").unwrap();

            println!("{} ./tests/data/clojure.clj", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn ksh() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/ksh.ksh"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/ksh.ksh"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just ksh, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/ksh.ksh").unwrap();

            println!("{} ./tests/data/ksh.ksh", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn ruby_env() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/ruby_env"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/ruby_env"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just ruby_env, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/ruby_env").unwrap();

            println!("{} ./tests/data/ruby_env", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn justfile() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/justfile"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/justfile"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just justfile, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/justfile").unwrap();

            println!("{} ./tests/data/justfile", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn sconstruct() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/SConstruct"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/SConstruct"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just sconstruct, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/SConstruct").unwrap();

            println!("{} ./tests/data/SConstruct", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn html() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/html.html"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/html.html"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just html, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/html.html").unwrap();

            println!("{} ./tests/data/html.html", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn arturo() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/arturo.art"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/arturo.art"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just arturo, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/arturo.art").unwrap();

            println!("{} ./tests/data/arturo.art", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn opentype() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/opentype.fea"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/opentype.fea"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just opentype, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/opentype.fea").unwrap();

            println!("{} ./tests/data/opentype.fea", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn fstar() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/fstar.fst"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/fstar.fst"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just fstar, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/fstar.fst").unwrap();

            println!("{} ./tests/data/fstar.fst", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn pkgbuild() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/PKGBUILD"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/PKGBUILD"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just pkgbuild, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/PKGBUILD").unwrap();

            println!("{} ./tests/data/PKGBUILD", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn metal() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/metal.metal"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/metal.metal"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just metal, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/metal.metal").unwrap();

            println!("{} ./tests/data/metal.metal", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn q() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/q.q"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/q.q"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just q, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/q.q").unwrap();

            println!("{} ./tests/data/q.q", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn bicep() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/bicep.bicep"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/bicep.bicep"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just bicep, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/bicep.bicep").unwrap();

            println!("{} ./tests/data/bicep.bicep", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn webassembly() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/webassembly.wat"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/webassembly.wat"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just webassembly, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/webassembly.wat").unwrap();

            println!("{} ./tests/data/webassembly.wat", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn eight() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/eight.8th"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/eight.8th"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just eight, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/eight.8th").unwrap();

            println!("{} ./tests/data/eight.8th", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn jq() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/jq.jq"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/jq.jq"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just jq, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/jq.jq").unwrap();

            println!("{} ./tests/data/jq.jq", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn arduino() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/arduino.ino"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/arduino.ino"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just arduino, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/arduino.ino").unwrap();

            println!("{} ./tests/data/arduino.ino", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn mojo() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/mojo.mojo"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/mojo.mojo"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just mojo, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/mojo.mojo").unwrap();

            println!("{} ./tests/data/mojo.mojo", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn d2() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/d2.d2"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/d2.d2"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just d2, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/d2.d2").unwrap();

            println!("{} ./tests/data/d2.d2", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn esdl() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/esdl.esdl"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/esdl.esdl"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just esdl, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/esdl.esdl").unwrap();

            println!("{} ./tests/data/esdl.esdl", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn dockerfile() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/Dockerfile"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/Dockerfile"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just dockerfile, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/Dockerfile").unwrap();

            println!("{} ./tests/data/Dockerfile", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn makefile() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/Makefile"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/Makefile"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just makefile, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/Makefile").unwrap();

            println!("{} ./tests/data/Makefile", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn visualbasic() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/visualbasic.vb"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/visualbasic.vb"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just visualbasic, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/visualbasic.vb").unwrap();

            println!("{} ./tests/data/visualbasic.vb", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn fennel() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/fennel.fnl"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/fennel.fnl"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just fennel, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/fennel.fnl").unwrap();

            println!("{} ./tests/data/fennel.fnl", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn poke() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/poke.pk"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/poke.pk"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just poke, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/poke.pk").unwrap();

            println!("{} ./tests/data/poke.pk", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn vue() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/vue.vue"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/vue.vue"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just vue, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/vue.vue").unwrap();

            println!("{} ./tests/data/vue.vue", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn crystal() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/crystal.cr"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/crystal.cr"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just crystal, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/crystal.cr").unwrap();

            println!("{} ./tests/data/crystal.cr", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn d() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/d.d"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/d.d"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just d, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/d.d").unwrap();

            println!("{} ./tests/data/d.d", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn ebuild() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/ebuild.ebuild"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/ebuild.ebuild"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just ebuild, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/ebuild.ebuild").unwrap();

            println!("{} ./tests/data/ebuild.ebuild", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn m4() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/m4.m4"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/m4.m4"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just m4, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/m4.m4").unwrap();

            println!("{} ./tests/data/m4.m4", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn scheme() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/scheme.scm"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/scheme.scm"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just scheme, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/scheme.scm").unwrap();

            println!("{} ./tests/data/scheme.scm", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn kakoune_script() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/kakoune_script.kak"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/kakoune_script.kak"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just kakoune_script, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/kakoune_script.kak").unwrap();

            println!("{} ./tests/data/kakoune_script.kak", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn kvlanguage() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/kvlanguage.kv"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/kvlanguage.kv"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just kvlanguage, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/kvlanguage.kv").unwrap();

            println!("{} ./tests/data/kvlanguage.kv", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn razor() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/razor.cshtml"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/razor.cshtml"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just razor, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/razor.cshtml").unwrap();

            println!("{} ./tests/data/razor.cshtml", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn vb6_cls() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/vb6_cls.cls"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/vb6_cls.cls"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just vb6_cls, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/vb6_cls.cls").unwrap();

            println!("{} ./tests/data/vb6_cls.cls", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn vbscript() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/vbscript.vbs"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/vbscript.vbs"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just vbscript, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/vbscript.vbs").unwrap();

            println!("{} ./tests/data/vbscript.vbs", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn cython() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/cython.pyx"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/cython.pyx"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just cython, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/cython.pyx").unwrap();

            println!("{} ./tests/data/cython.pyx", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn razorcomponent() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/razorcomponent.razor"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/razorcomponent.razor"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just razorcomponent, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/razorcomponent.razor").unwrap();

            println!("{} ./tests/data/razorcomponent.razor", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn templ() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/templ.templ"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/templ.templ"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just templ, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/templ.templ").unwrap();

            println!("{} ./tests/data/templ.templ", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn gherkin() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/gherkin.feature"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/gherkin.feature"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just gherkin, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/gherkin.feature").unwrap();

            println!("{} ./tests/data/gherkin.feature", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn zig() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/zig.zig"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/zig.zig"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just zig, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/zig.zig").unwrap();

            println!("{} ./tests/data/zig.zig", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn stan() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/stan.stan"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/stan.stan"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just stan, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/stan.stan").unwrap();

            println!("{} ./tests/data/stan.stan", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn roc() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/roc.roc"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/roc.roc"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just roc, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/roc.roc").unwrap();

            println!("{} ./tests/data/roc.roc", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn vb6_frm() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/vb6_frm.frm"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/vb6_frm.frm"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just vb6_frm, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/vb6_frm.frm").unwrap();

            println!("{} ./tests/data/vb6_frm.frm", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn ttcn() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/ttcn.ttcn3"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/ttcn.ttcn3"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just ttcn, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/ttcn.ttcn3").unwrap();

            println!("{} ./tests/data/ttcn.ttcn3", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn gdb() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/gdb.gdb"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/gdb.gdb"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just gdb, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/gdb.gdb").unwrap();

            println!("{} ./tests/data/gdb.gdb", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn wgsl() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/wgsl.wgsl"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/wgsl.wgsl"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just wgsl, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/wgsl.wgsl").unwrap();

            println!("{} ./tests/data/wgsl.wgsl", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn ftl() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/ftl.ftl"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/ftl.ftl"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just ftl, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/ftl.ftl").unwrap();

            println!("{} ./tests/data/ftl.ftl", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn velocity() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/velocity.vm"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/velocity.vm"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just velocity, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/velocity.vm").unwrap();

            println!("{} ./tests/data/velocity.vm", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn solidity() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/solidity.sol"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/solidity.sol"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just solidity, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/solidity.sol").unwrap();

            println!("{} ./tests/data/solidity.sol", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn codeql() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/codeql.ql"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/codeql.ql"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just codeql, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/codeql.ql").unwrap();

            println!("{} ./tests/data/codeql.ql", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn kaem() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/kaem.kaem"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/kaem.kaem"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just kaem, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/kaem.kaem").unwrap();

            println!("{} ./tests/data/kaem.kaem", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn dust() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/dust.dust"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/dust.dust"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just dust, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/dust.dust").unwrap();

            println!("{} ./tests/data/dust.dust", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn tera() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/Tera.tera"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/Tera.tera"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just tera, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/Tera.tera").unwrap();

            println!("{} ./tests/data/Tera.tera", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn cangjie() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/cangjie.cj"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/cangjie.cj"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just cangjie, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/cangjie.cj").unwrap();

            println!("{} ./tests/data/cangjie.cj", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn srecode() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/srecode.srt"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/srecode.srt"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just srecode, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/srecode.srt").unwrap();

            println!("{} ./tests/data/srecode.srt", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn openscad() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/openscad.scad"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/openscad.scad"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just openscad, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/openscad.scad").unwrap();

            println!("{} ./tests/data/openscad.scad", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn swift() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/swift.swift"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/swift.swift"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just swift, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/swift.swift").unwrap();

            println!("{} ./tests/data/swift.swift", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn janet() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/janet.janet"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/janet.janet"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just janet, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/janet.janet").unwrap();

            println!("{} ./tests/data/janet.janet", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn twig() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/twig.twig"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/twig.twig"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just twig, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/twig.twig").unwrap();

            println!("{} ./tests/data/twig.twig", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn gleam() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/gleam.gleam"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/gleam.gleam"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just gleam, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/gleam.gleam").unwrap();

            println!("{} ./tests/data/gleam.gleam", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn circom() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/circom.circom"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/circom.circom"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just circom, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/circom.circom").unwrap();

            println!("{} ./tests/data/circom.circom", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn pony() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/pony.pony"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/pony.pony"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just pony, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/pony.pony").unwrap();

            println!("{} ./tests/data/pony.pony", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn meson() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/meson.build"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/meson.build"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just meson, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/meson.build").unwrap();

            println!("{} ./tests/data/meson.build", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn koka() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/koka.kk"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/koka.kk"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just koka, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/koka.kk").unwrap();

            println!("{} ./tests/data/koka.kk", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn pug() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/pug.pug"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/pug.pug"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just pug, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/pug.pug").unwrap();

            println!("{} ./tests/data/pug.pug", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn raku() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/raku.raku"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/raku.raku"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just raku, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/raku.raku").unwrap();

            println!("{} ./tests/data/raku.raku", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn k() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/k.k"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/k.k"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just k, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/k.k").unwrap();

            println!("{} ./tests/data/k.k", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn vb6_bas() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/vb6_bas.bas"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/vb6_bas.bas"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just vb6_bas, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/vb6_bas.bas").unwrap();

            println!("{} ./tests/data/vb6_bas.bas", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn awk() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/awk.awk"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/awk.awk"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just awk, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/awk.awk").unwrap();

            println!("{} ./tests/data/awk.awk", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn ruby() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/ruby.rb"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/ruby.rb"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just ruby, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/ruby.rb").unwrap();

            println!("{} ./tests/data/ruby.rb", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn slang() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/slang.slang"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/slang.slang"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just slang, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/slang.slang").unwrap();

            println!("{} ./tests/data/slang.slang", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn odin() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/odin.odin"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/odin.odin"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just odin, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/odin.odin").unwrap();

            println!("{} ./tests/data/odin.odin", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn menhir() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/menhir.mly"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/menhir.mly"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just menhir, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/menhir.mly").unwrap();

            println!("{} ./tests/data/menhir.mly", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn javascript() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/javascript.js"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/javascript.js"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just javascript, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/javascript.js").unwrap();

            println!("{} ./tests/data/javascript.js", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn cmake() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/cmake.cmake"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/cmake.cmake"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just cmake, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/cmake.cmake").unwrap();

            println!("{} ./tests/data/cmake.cmake", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn rakefile() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/Rakefile"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/Rakefile"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just rakefile, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/Rakefile").unwrap();

            println!("{} ./tests/data/Rakefile", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn liquid() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/liquid.liquid"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/liquid.liquid"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just liquid, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/liquid.liquid").unwrap();

            println!("{} ./tests/data/liquid.liquid", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn urweb_urp() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/urweb_urp.urp"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/urweb_urp.urp"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just urweb_urp, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/urweb_urp.urp").unwrap();

            println!("{} ./tests/data/urweb_urp.urp", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn stylus() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/stylus.styl"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/stylus.styl"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just stylus, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/stylus.styl").unwrap();

            println!("{} ./tests/data/stylus.styl", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn go() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/go.go"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/go.go"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just go, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/go.go").unwrap();

            println!("{} ./tests/data/go.go", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn bazel() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/bazel.bzl"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/bazel.bzl"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just bazel, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/bazel.bzl").unwrap();

            println!("{} ./tests/data/bazel.bzl", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn rust() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/rust.rs"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/rust.rs"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just rust, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/rust.rs").unwrap();

            println!("{} ./tests/data/rust.rs", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn edgeql() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/edgeql.edgeql"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/edgeql.edgeql"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just edgeql, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/edgeql.edgeql").unwrap();

            println!("{} ./tests/data/edgeql.edgeql", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn snakefile() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/Snakefile"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/Snakefile"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just snakefile, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/Snakefile").unwrap();

            println!("{} ./tests/data/Snakefile", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn bean() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/bean.bean"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/bean.bean"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just bean, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/bean.bean").unwrap();

            println!("{} ./tests/data/bean.bean", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn asn1() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/asn1.asn1"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/asn1.asn1"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just asn1, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/asn1.asn1").unwrap();

            println!("{} ./tests/data/asn1.asn1", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn edn() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/edn.edn"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/edn.edn"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just edn, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/edn.edn").unwrap();

            println!("{} ./tests/data/edn.edn", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn bitbake() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/bitbake.bb"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/bitbake.bb"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just bitbake, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/bitbake.bb").unwrap();

            println!("{} ./tests/data/bitbake.bb", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn asciidoc() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/asciidoc.adoc"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/asciidoc.adoc"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just asciidoc, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/asciidoc.adoc").unwrap();

            println!("{} ./tests/data/asciidoc.adoc", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn flatbuffers() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/flatbuffers.fbs"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/flatbuffers.fbs"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just flatbuffers, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/flatbuffers.fbs").unwrap();

            println!("{} ./tests/data/flatbuffers.fbs", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn fsharp() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/fsharp.fs"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/fsharp.fs"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just fsharp, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/fsharp.fs").unwrap();

            println!("{} ./tests/data/fsharp.fs", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn puppet() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/puppet.pp"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/puppet.pp"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just puppet, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/puppet.pp").unwrap();

            println!("{} ./tests/data/puppet.pp", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn apl() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/apl.apl"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/apl.apl"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just apl, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/apl.apl").unwrap();

            println!("{} ./tests/data/apl.apl", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn gas() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/gas.S"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/gas.S"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just gas, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/gas.S").unwrap();

            println!("{} ./tests/data/gas.S", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn graphql() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/graphql.gql"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/graphql.gql"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just graphql, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/graphql.gql").unwrap();

            println!("{} ./tests/data/graphql.gql", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn thrift() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/thrift.thrift"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/thrift.thrift"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just thrift, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/thrift.thrift").unwrap();

            println!("{} ./tests/data/thrift.thrift", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn livescript() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/livescript.ls"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/livescript.ls"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just livescript, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/livescript.ls").unwrap();

            println!("{} ./tests/data/livescript.ls", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn hpp() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/hpp.hpp"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/hpp.hpp"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just hpp, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/hpp.hpp").unwrap();

            println!("{} ./tests/data/hpp.hpp", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn monkeyc() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/monkeyc.mc"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/monkeyc.mc"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just monkeyc, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/monkeyc.mc").unwrap();

            println!("{} ./tests/data/monkeyc.mc", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn uiua() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/uiua.ua"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/uiua.ua"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just uiua, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/uiua.ua").unwrap();

            println!("{} ./tests/data/uiua.ua", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn jsonnet() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/jsonnet.jsonnet"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/jsonnet.jsonnet"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just jsonnet, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/jsonnet.jsonnet").unwrap();

            println!("{} ./tests/data/jsonnet.jsonnet", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn lalrpop() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/lalrpop.lalrpop"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/lalrpop.lalrpop"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just lalrpop, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/lalrpop.lalrpop").unwrap();

            println!("{} ./tests/data/lalrpop.lalrpop", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn python() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/python.py"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/python.py"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just python, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/python.py").unwrap();

            println!("{} ./tests/data/python.py", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn daml() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/Daml.daml"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/Daml.daml"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just daml, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/Daml.daml").unwrap();

            println!("{} ./tests/data/Daml.daml", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn xsl() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/xsl.xsl"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/xsl.xsl"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just xsl, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/xsl.xsl").unwrap();

            println!("{} ./tests/data/xsl.xsl", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn pcss() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/pcss.pcss"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/pcss.pcss"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just pcss, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/pcss.pcss").unwrap();

            println!("{} ./tests/data/pcss.pcss", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn jinja2() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/jinja2.j2"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/jinja2.j2"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just jinja2, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/jinja2.j2").unwrap();

            println!("{} ./tests/data/jinja2.j2", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn emacs_dev_env() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/emacs_dev_env.ede"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/emacs_dev_env.ede"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just emacs_dev_env, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/emacs_dev_env.ede").unwrap();

            println!("{} ./tests/data/emacs_dev_env.ede", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn powershell() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/powershell.ps1"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/powershell.ps1"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just powershell, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/powershell.ps1").unwrap();

            println!("{} ./tests/data/powershell.ps1", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn pofile_pot() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/pofile_pot.pot"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/pofile_pot.pot"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just pofile_pot, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/pofile_pot.pot").unwrap();

            println!("{} ./tests/data/pofile_pot.pot", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn shaderlab() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/shaderlab.shader"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/shaderlab.shader"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just shaderlab, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/shaderlab.shader").unwrap();

            println!("{} ./tests/data/shaderlab.shader", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn typescript() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/typescript.ts"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/typescript.ts"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just typescript, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/typescript.ts").unwrap();

            println!("{} ./tests/data/typescript.ts", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn ats() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/ats.dats"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/ats.dats"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just ats, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/ats.dats").unwrap();

            println!("{} ./tests/data/ats.dats", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn vhdl() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/vhdl.vhd"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/vhdl.vhd"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just vhdl, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/vhdl.vhd").unwrap();

            println!("{} ./tests/data/vhdl.vhd", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn hex2() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/hex2.hex2"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/hex2.hex2"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just hex2, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/hex2.hex2").unwrap();

            println!("{} ./tests/data/hex2.hex2", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn gohtml() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/gohtml.gohtml"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/gohtml.gohtml"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just gohtml, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/gohtml.gohtml").unwrap();

            println!("{} ./tests/data/gohtml.gohtml", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn qml() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/qml.qml"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/qml.qml"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just qml, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/qml.qml").unwrap();

            println!("{} ./tests/data/qml.qml", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn urweb() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/urweb.ur"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/urweb.ur"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just urweb, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/urweb.ur").unwrap();

            println!("{} ./tests/data/urweb.ur", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn unison() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/unison.u"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/unison.u"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just unison, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/unison.u").unwrap();

            println!("{} ./tests/data/unison.u", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn yaml() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/yaml.yaml"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/yaml.yaml"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just yaml, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/yaml.yaml").unwrap();

            println!("{} ./tests/data/yaml.yaml", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn svelte() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/svelte.svelte"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/svelte.svelte"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just svelte, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/svelte.svelte").unwrap();

            println!("{} ./tests/data/svelte.svelte", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn hex1() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/hex1.hex1"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/hex1.hex1"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just hex1, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/hex1.hex1").unwrap();

            println!("{} ./tests/data/hex1.hex1", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn pofile() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/pofile.po"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/pofile.po"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just pofile, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/pofile.po").unwrap();

            println!("{} ./tests/data/pofile.po", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn vqe() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/vqe.qasm"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/vqe.qasm"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just vqe, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/vqe.qasm").unwrap();

            println!("{} ./tests/data/vqe.qasm", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn stata() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/stata.do"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/stata.do"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just stata, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/stata.do").unwrap();

            println!("{} ./tests/data/stata.do", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn zencode() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/zencode.zs"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/zencode.zs"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just zencode, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/zencode.zs").unwrap();

            println!("{} ./tests/data/zencode.zs", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn llvm() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/llvm.ll"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/llvm.ll"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just llvm, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/llvm.ll").unwrap();

            println!("{} ./tests/data/llvm.ll", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn moduledef() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/moduledef.def"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/moduledef.def"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just moduledef, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/moduledef.def").unwrap();

            println!("{} ./tests/data/moduledef.def", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn cuda() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/cuda.cu"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/cuda.cu"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just cuda, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/cuda.cu").unwrap();

            println!("{} ./tests/data/cuda.cu", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn lolcode() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/lolcode.lol"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/lolcode.lol"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just lolcode, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/lolcode.lol").unwrap();

            println!("{} ./tests/data/lolcode.lol", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn sql() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/sql.sql"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/sql.sql"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just sql, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/sql.sql").unwrap();

            println!("{} ./tests/data/sql.sql", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn tsx() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/tsx.tsx"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/tsx.tsx"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just tsx, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/tsx.tsx").unwrap();

            println!("{} ./tests/data/tsx.tsx", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn hcl() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/hcl.tf"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/hcl.tf"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just hcl, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/hcl.tf").unwrap();

            println!("{} ./tests/data/hcl.tf", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn org_mode() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/org_mode.org"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/org_mode.org"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just org_mode, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/org_mode.org").unwrap();

            println!("{} ./tests/data/org_mode.org", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn modelica() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/Modelica.mo"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/Modelica.mo"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just modelica, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/Modelica.mo").unwrap();

            println!("{} ./tests/data/Modelica.mo", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn cue() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/cue.cue"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/cue.cue"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just cue, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/cue.cue").unwrap();

            println!("{} ./tests/data/cue.cue", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn nqp() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/nqp.nqp"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/nqp.nqp"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just nqp, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/nqp.nqp").unwrap();

            println!("{} ./tests/data/nqp.nqp", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn haml() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/haml.haml"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/haml.haml"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just haml, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/haml.haml").unwrap();

            println!("{} ./tests/data/haml.haml", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn mlatu() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/mlatu.mlt"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/mlatu.mlt"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just mlatu, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/mlatu.mlt").unwrap();

            println!("{} ./tests/data/mlatu.mlt", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn msbuild() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/MSBuild.csproj"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/MSBuild.csproj"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just msbuild, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/MSBuild.csproj").unwrap();

            println!("{} ./tests/data/MSBuild.csproj", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn stratego() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/stratego.str"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/stratego.str"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just stratego, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/stratego.str").unwrap();

            println!("{} ./tests/data/stratego.str", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn forgecfg() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/forgecfg.cfg"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/forgecfg.cfg"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just forgecfg, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/forgecfg.cfg").unwrap();

            println!("{} ./tests/data/forgecfg.cfg", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn emojicode() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/emojicode.🍇"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/emojicode.🍇"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just emojicode, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/emojicode.🍇").unwrap();

            println!("{} ./tests/data/emojicode.🍇", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn cairo() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/cairo.cairo"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/cairo.cairo"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just cairo, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/cairo.cairo").unwrap();

            println!("{} ./tests/data/cairo.cairo", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn zokrates() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/zokrates.zok"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/zokrates.zok"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just zokrates, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/zokrates.zok").unwrap();

            println!("{} ./tests/data/zokrates.zok", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn csharp() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/csharp.cs"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/csharp.cs"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just csharp, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/csharp.cs").unwrap();

            println!("{} ./tests/data/csharp.cs", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn glimmer_ts() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/glimmer_ts.gts"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/glimmer_ts.gts"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just glimmer_ts, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/glimmer_ts.gts").unwrap();

            println!("{} ./tests/data/glimmer_ts.gts", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn redscript() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/redscript.reds"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/redscript.reds"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just redscript, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/redscript.reds").unwrap();

            println!("{} ./tests/data/redscript.reds", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn hledger() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/hledger.hledger"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/hledger.hledger"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just hledger, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/hledger.hledger").unwrap();

            println!("{} ./tests/data/hledger.hledger", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn ballerina() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/ballerina.bal"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/ballerina.bal"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just ballerina, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/ballerina.bal").unwrap();

            println!("{} ./tests/data/ballerina.bal", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn example() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/example.umpl"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/example.umpl"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just example, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/example.umpl").unwrap();

            println!("{} ./tests/data/example.umpl", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn cpp() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/cpp.cpp"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/cpp.cpp"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just cpp, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/cpp.cpp").unwrap();

            println!("{} ./tests/data/cpp.cpp", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn headache() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/headache.ha"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/headache.ha"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just headache, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/headache.ha").unwrap();

            println!("{} ./tests/data/headache.ha", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn elvish() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/elvish.elv"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/elvish.elv"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just elvish, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/elvish.elv").unwrap();

            println!("{} ./tests/data/elvish.elv", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn logtalk() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/logtalk.lgt"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/logtalk.lgt"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just logtalk, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/logtalk.lgt").unwrap();

            println!("{} ./tests/data/logtalk.lgt", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn ruby_html() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/ruby_html.erb"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/ruby_html.erb"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just ruby_html, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/ruby_html.erb").unwrap();

            println!("{} ./tests/data/ruby_html.erb", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn hex0() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/hex0.hex0"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/hex0.hex0"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just hex0, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/hex0.hex0").unwrap();

            println!("{} ./tests/data/hex0.hex0", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn java() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/java.java"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/java.java"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just java, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/java.java").unwrap();

            println!("{} ./tests/data/java.java", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn bqn() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/bqn.bqn"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/bqn.bqn"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just bqn, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/bqn.bqn").unwrap();

            println!("{} ./tests/data/bqn.bqn", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn cil() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/cil.cil"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/cil.cil"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just cil, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/cil.cil").unwrap();

            println!("{} ./tests/data/cil.cil", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn tact() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/tact.tact"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/tact.tact"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just tact, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/tact.tact").unwrap();

            println!("{} ./tests/data/tact.tact", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn m1() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/m1.m1"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/m1.m1"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just m1, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/m1.m1").unwrap();

            println!("{} ./tests/data/m1.m1", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn slint() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/slint.slint"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/slint.slint"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just slint, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/slint.slint").unwrap();

            println!("{} ./tests/data/slint.slint", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn futhark() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/futhark.fut"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/futhark.fut"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just futhark, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/futhark.fut").unwrap();

            println!("{} ./tests/data/futhark.fut", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn phix() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/phix.e"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/phix.e"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just phix, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/phix.e").unwrap();

            println!("{} ./tests/data/phix.e", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn gdshader() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/gdshader.gdshader"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/gdshader.gdshader"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just gdshader, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/gdshader.gdshader").unwrap();

            println!("{} ./tests/data/gdshader.gdshader", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
        #[test]
        fn cppm() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/data/cppm.cppm"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/data/cppm.cppm"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just cppm, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/data/cppm.cppm").unwrap();

            println!("{} ./tests/data/cppm.cppm", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
#[cfg(test)]
mod embedding {
use super::*;
        
        #[test]
        fn file_triggeringprincipal_frame_1() {
            const _: &str = include_str!(r###"/Users/lzy/pro/UserFB/workspace/C01016/attempts/20261209T232938202758Z/repo/tests/embedding/file_triggeringprincipal_frame_1.html"###);
            let mut languages = Languages::new();
            languages.get_statistics(&["./tests/embedding/file_triggeringprincipal_frame_1.html"], &[], &Config::default());

            if languages.len() != 1 {
                panic!("wrong languages detected: expected just file_triggeringprincipal_frame_1, found {:?}",
                       languages.into_iter().collect::<Vec<_>>());
            }

            let (name, language) = languages.into_iter().next().unwrap();
            let mut language = language.summarise();

            let contents = fs::read_to_string("./tests/embedding/file_triggeringprincipal_frame_1.html").unwrap();

            println!("{} ./tests/embedding/file_triggeringprincipal_frame_1.html", name);
            assert_eq!(get_digit!(LINES, contents), language.lines());
            println!("{} LINES MATCH", name);
            assert_eq!(get_digit!(CODE, contents), language.code);
            println!("{} CODE MATCH", name);
            assert_eq!(get_digit!(COMMENTS, contents), language.comments);
            println!("{} COMMENTS MATCH", name);
            assert_eq!(get_digit!(BLANKS, contents), language.blanks);
            println!("{} BLANKS MATCH", name);

            let report = language.reports.pop().unwrap();
            let stats = report.stats.summarise();

            assert_eq!(language.lines(), stats.lines());
            assert_eq!(language.code, stats.code);
            assert_eq!(language.comments, stats.comments);
            assert_eq!(language.blanks, stats.blanks);
        }
        
}