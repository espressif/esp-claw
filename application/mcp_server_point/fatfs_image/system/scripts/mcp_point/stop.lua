return require("thread").stop(args.job_id and args.job_id ~= "" and args.job_id or args.name)
