return require("thread").get(args.job_id and args.job_id ~= "" and args.job_id or args.name)
