# EC2 Deployment Guide (Free Tier)

This guide will help you deploy the Market Data Handler project to a free AWS EC2 instance.

## Prerequisites

- AWS Account with free tier eligibility
- SSH key pair created in AWS
- Basic familiarity with AWS console

## Step 1: Launch a Free EC2 Instance

1. Go to [AWS EC2 Console](https://console.aws.amazon.com/ec2/)
2. Click **Launch Instances**
3. Select **Ubuntu Server 20.04 LTS** (Free tier eligible)
4. Choose **t2.micro** instance (1GB RAM, 1 vCPU - Free tier)
5. Configure security group:
   - Allow SSH (port 22)
   - Allow HTTP (port 80) - for Grafana if needed
   - Allow custom TCP (port 9090) - for Prometheus
   - Allow custom TCP (port 3000) - for Grafana
6. Review and launch with your SSH key pair

## Step 2: Connect to Your Instance

```bash
chmod 400 your-key.pem
ssh -i your-key.pem ubuntu@your-ec2-public-ip
```

## Step 3: Install Dependencies

Update and install required tools:

```bash
# Update system
sudo apt-get update && sudo apt-get upgrade -y

# Install build tools
sudo apt-get install -y \
  build-essential \
  git \
  curl \
  wget \
  gcc \
  g++ \
  make \
  cmake \
  openjdk-11-jdk

# Install Bazel
curl https://bazel.build/bazel-release.pub.gpg | sudo apt-key add -
echo "deb [arch=amd64] https://storage.googleapis.com/bazel-apt stable jdk1.8" | sudo tee /etc/apt/sources.list.d/bazel.list
sudo apt-get update && sudo apt-get install -y bazel

# Verify installations
bazel --version
gcc --version
```

## Step 4: Clone the Repository

```bash
cd /home/ubuntu
git clone https://github.com/junhuabrave/filter.git
cd filter
```

## Step 5: Build the Project

```bash
# Build the main application
bazel build //src:main

# Run the tests (this may take a few minutes on t2.micro)
bazel test //tests:all --test_output=all
```

**Note on t2.micro**: Building and testing may be slow due to limited CPU/RAM. Be patient!

## Step 6: Run the Application

### Option A: Run Tests Only
```bash
bazel test //tests:all
```

### Option B: Run Main Application
```bash
bazel run //src:main
```

### Option C: Build Release Binary
```bash
bazel build -c opt //src:main
./bazel-bin/src/main
```

## Step 7: Monitor with Prometheus/Grafana (Optional)

If you want to set up monitoring:

```bash
# Install Docker
sudo apt-get install -y docker.io docker-compose
sudo usermod -aG docker ubuntu

# Start Docker services
docker-compose up -d

# Access services
# Prometheus: http://your-ec2-ip:9090
# Grafana: http://your-ec2-ip:3000
```

## Troubleshooting

### Out of Memory Error
The t2.micro has only 1GB RAM. If you hit OOM during building:
```bash
# Use less parallelism
bazel build --jobs=1 //src:main
```

### Bazel Cache Issues
```bash
# Clean cache
bazel clean --all
bazel build //src:main
```

### Slow Build Performance
This is expected on t2.micro. Consider:
- Upgrading to `t3.small` (still relatively free tier friendly)
- Running builds during off-peak hours
- Using incremental builds (bazel rebuilds only changed files)

## Performance Notes

On **t2.micro**:
- Build time: ~2-5 minutes
- Test time: ~1-2 minutes
- Memory pool throughput test: 18.2M ops/sec (as tested)

On **t3.small/t3.medium** (recommended):
- Build time: ~30-60 seconds
- Test time: ~15-30 seconds
- Better overall experience

## Next Steps

1. **Monitor Builds**: Watch the Bazel output to see build progress
2. **Check Logs**: Application logs appear in terminal output
3. **Modify Code**: Edit files locally, push to GitHub, pull on EC2
4. **Scale Up**: Move to larger instance type if needed for production

## Useful Commands

```bash
# Check available disk space
df -h

# Monitor memory usage
free -h

# Check CPU info
nproc  # number of CPU cores

# View system info
uname -a

# Check Bazel status
bazel info
```

## Stopping the Instance

When done testing:
```bash
# On your local machine
# Go to AWS Console > Instances > Stop Instance
# (Stopping is free, only Elastic IPs incur charges)
```

## Security Notes

- Keep your SSH key secure
- Don't commit SSH keys to GitHub
- Use IAM roles for AWS credentials instead of hardcoding
- Restrict security group to your IP for SSH access

## Questions?

Refer to the main [README.md](README.md) for project details or check [START_HERE.md](START_HERE.md) for architecture overview.
